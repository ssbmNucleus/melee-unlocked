// SPDX-License-Identifier: GPL-2.0-or-later
#define NOMINMAX
#include "cosmetic_mods_internal.h"
#include "stage_dat_safety.h"
#include "../runtime/abi/mu_stage_limits.h"
#include "../runtime/abi/mu_host_aram.h"
#include "../runtime/gx/companion_texture_match.h"
#include "effect_slots_fixture.h"
#include "stored_zip_fixture.h"
#include "sound_bank_fixture.h"
#include "release_scope.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using zip_fixture::stored_zip;
using host::cosmetics::cosmetic_internal::kStrictOnlineStages;

static std::string g_disc_target;
static std::vector<uint8_t> g_disc_bytes;
// A test disc with several files: name -> (offset, size) inside g_disc_bytes. Looked up first.
static std::map<std::string, std::pair<uint32_t, uint32_t>> g_disc_table;
// The cosmetic catalog (cosmetic_*.cpp) only needs runtime logging; keep this unit target independent of generated
// guest code and the rest of the Windows renderer/runtime.
namespace host {
void log(const char* format, ...) {
  va_list args; va_start(args, format); std::vfprintf(stdout, format, args); va_end(args);
  std::fputc('\n', stdout);
}
DiscFileResult disc_find_file(const std::string& path, uint32_t* offset, uint32_t* size) {
  const auto listed = g_disc_table.find(path);
  if (listed != g_disc_table.end()) { *offset = listed->second.first; *size = listed->second.second; return DiscFileResult::Found; }
  if (path != g_disc_target || ::g_disc_bytes.empty()) return DiscFileResult::Missing;
  *offset = 0; *size = (uint32_t)::g_disc_bytes.size(); return DiscFileResult::Found;
}
bool disc_read(uint32_t offset, void* out, uint32_t size) {
  if ((uint64_t)offset + size > ::g_disc_bytes.size()) return false;
  std::memcpy(out, ::g_disc_bytes.data() + offset, size); return true;
}
}

namespace {
int failures = 0;
void check(bool condition, const char* message) {
  if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
uint32_t read_be32(const uint8_t* p);
void be32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
  out[offset] = (uint8_t)(value >> 24); out[offset + 1] = (uint8_t)(value >> 16);
  out[offset + 2] = (uint8_t)(value >> 8); out[offset + 3] = (uint8_t)value;
}
// Each root names a zeroed block that holds a whole joint (0x40 bytes): a costume's skeleton is then
// one plain joint, as the structure check reads it.
std::vector<uint8_t> rooted_dat(const std::vector<std::string>& roots) {
  const uint32_t data_size = 0x40 + 4 * (uint32_t)roots.size();
  const size_t root_table = 0x20 + data_size, strings = root_table + roots.size() * 8;
  size_t string_bytes = 0;
  for (const auto& root : roots) string_bytes += root.size() + 1;
  std::vector<uint8_t> bytes(strings + string_bytes, 0);
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 8, 0); be32(bytes, 12, (uint32_t)roots.size()); be32(bytes, 16, 0);
  size_t name_offset = 0;
  for (size_t i = 0; i < roots.size(); ++i) {
    be32(bytes, root_table + i * 8, (uint32_t)(i * 4));
    be32(bytes, root_table + i * 8 + 4, (uint32_t)name_offset);
    std::memcpy(bytes.data() + strings + name_offset, roots[i].c_str(), roots[i].size() + 1);
    name_offset += roots[i].size() + 1;
  }
  return bytes;
}
std::vector<uint8_t> fighter_sound_dat(bool modded) {
  constexpr uint32_t data_size = 0x100 + 318 * 0x18 + 76;
  constexpr uint32_t motions = 0x100, script = motions + 318 * 0x18;
  constexpr uint32_t reloc_count = 319;
  const size_t reloc_start = 0x20 + data_size;
  const size_t root_table = reloc_start + reloc_count * 4;
  const size_t strings = root_table + 8;
  const std::string root = "ftData";
  std::vector<uint8_t> bytes(strings + root.size() + 1, 0);
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 8, reloc_count); be32(bytes, 12, 1); be32(bytes, 16, 0);
  const size_t data = 0x20;
  be32(bytes, data + 0x0C, motions);
  be32(bytes, reloc_start, 0x0C);
  for (uint32_t i = 0; i < 318; ++i) {
    const uint32_t at = motions + i * 0x18 + 0x0C;
    be32(bytes, data + at, script);
    be32(bytes, reloc_start + 4 + i * 4, at);
  }
  be32(bytes, data + script, 0x11u << 26);
  be32(bytes, data + script + 4, modded ? 0x12345678 : 0x11111111);
  be32(bytes, data + script + 8, modded ? 0x87654321 : 0x22222222);
  be32(bytes, data + script + 12, 0x0Bu << 26);
  be32(bytes, data + script + 16, modded ? 0xDEADBEEF : 0xABCDEF01);
  be32(bytes, data + script + 20, 0x13572468);
  be32(bytes, data + script + 24, 0x2468ACE2);
  be32(bytes, data + script + 28, modded ? 0xFEDCBAA5 : 0x2468ACE2);
  be32(bytes, data + script + 32, 0x22u << 26);
  be32(bytes, data + script + 36, 0x10203040);
  be32(bytes, data + script + 40, modded ? 0xFFEEDDCC : 0x11223344);
  be32(bytes, data + script + 44, 0x26u << 26);
  for (uint32_t i = 1; i <= 6; ++i)
    be32(bytes, data + script + 44 + 4 * i, modded ? 0xA0000000 + i : 0xB0000000 + i);
  be32(bytes, data + script + 72, 0);
  be32(bytes, root_table, 0); be32(bytes, root_table + 4, 0);
  std::memcpy(bytes.data() + strings, root.c_str(), root.size() + 1);
  return bytes;
}
void test_fighter_sound_overlay() {
  const auto clean = fighter_sound_dat(false), mod = fighter_sound_dat(true);
  std::vector<uint8_t> merged;
  std::string error;
  check(host::cosmetics::testing::merge_fighter_sounds(clean, mod, 2, &merged, &error),
        "merge fighter sound fields");
  if (merged.empty()) return;
  const size_t script = 0x20 + 0x100 + 318 * 0x18;
  check(read_be32(merged.data() + script + 4) == 0x12345678, "direct sound ID copied");
  check(read_be32(merged.data() + script + 8) == 0x87654321, "sound volume and pan copied");
  check(read_be32(merged.data() + script + 28) == 0x2468ACE5,
        "hitbox sound kind copied without other hitbox flags");
  check(read_be32(merged.data() + script + 16) == 0xABCDEF01 &&
        read_be32(merged.data() + script + 24) == 0x2468ACE2,
        "non-sound hitbox words remain from clean file");
  check(read_be32(merged.data() + script + 40) == 0x1122334C,
        "throw hitbox sound kind is copied without gameplay bits");
  check(read_be32(merged.data() + script + 48) == 0xA0000001 &&
        read_be32(merged.data() + script + 68) == 0xA0000006,
        "randomized move sound IDs are copied");
  check(read_be32(merged.data() + script + 72) == 0, "script terminator preserved");
  auto invalid = clean;
  be32(invalid, script, 0x3Fu << 26);
  const bool invalid_accepted = host::cosmetics::testing::merge_fighter_sounds(invalid, mod, 2, &merged, &error);
  check(!invalid_accepted,
        "reject unsupported script opcodes");
}

std::vector<uint8_t> visual_dat(bool with_gameplay_tables = false) {
  constexpr uint32_t data_size = 0x400;
  constexpr uint32_t image_pointer = 0x50, palette_pointer = 0x54;
  constexpr uint32_t image_descriptor = 0x100, palette_descriptor = 0x340;
  // The stage map (the root, at 0) lists one model, an empty record: a stage file has a model list
  // (model_check.h refuses a map without one, as the game reads its models by number).
  constexpr uint32_t model_list = 0x08, models = 0x3A0;
  constexpr uint32_t collision = 0x60, collision_joints = 0x90, ground_params = 0x120;
  std::vector<uint32_t> relocations{
      model_list, image_pointer, palette_pointer, image_descriptor, palette_descriptor};
  if (with_gameplay_tables) relocations.push_back(collision + 0x24);
  const std::array<std::pair<uint32_t, std::string>, 3> roots{{
      {0, "map_head"}, {collision, "coll_data"}, {ground_params, "grGroundParam"}}};
  const uint32_t root_count = with_gameplay_tables ? (uint32_t)roots.size() : 1;
  const size_t root_table = 0x20 + data_size + relocations.size() * 4, strings = root_table + root_count * 8;
  std::vector<uint8_t> bytes(strings, 0);
  for (uint32_t i = 0; i < root_count; ++i) {
    be32(bytes, root_table + i * 8, roots[i].first);
    be32(bytes, root_table + i * 8 + 4, (uint32_t)(bytes.size() - strings));
    bytes.insert(bytes.end(), roots[i].second.begin(), roots[i].second.end());
    bytes.push_back(0);
  }
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 8, (uint32_t)relocations.size()); be32(bytes, 12, root_count);
  be32(bytes, 0x20 + model_list, models); be32(bytes, 0x20 + model_list + 4, 1);
  if (with_gameplay_tables) {
    // One collision joint with empty vertex and line ranges.
    be32(bytes, 0x20 + collision + 0x24, collision_joints);
    be32(bytes, 0x20 + collision + 0x28, 1);
  }
  // A bounded TObj-like pair points to independently relocated image and palette descriptors.
  be32(bytes, 0x20 + image_pointer, image_descriptor);
  be32(bytes, 0x20 + palette_pointer, palette_descriptor);
  be32(bytes, 0x20 + image_descriptor, 0x200);
  bytes[0x20 + image_descriptor + 4] = 0; bytes[0x20 + image_descriptor + 5] = 8;
  bytes[0x20 + image_descriptor + 6] = 0; bytes[0x20 + image_descriptor + 7] = 8;
  be32(bytes, 0x20 + image_descriptor + 8, 6); // RGBA8, 8x8 = 256 bytes
  be32(bytes, 0x20 + palette_descriptor, 0x380);
  be32(bytes, 0x20 + palette_descriptor + 4, 1);
  bytes[0x20 + palette_descriptor + 12] = 0;
  bytes[0x20 + palette_descriptor + 13] = 16;
  for (size_t i = 0; i < relocations.size(); ++i)
    be32(bytes, 0x20 + data_size + i * 4, relocations[i]);
  return bytes;
}
std::vector<uint8_t> effect_dat(const std::string& root, uint16_t color = 0xfc00,
                                uint32_t data_size = 0xc00,
                                std::array<uint32_t, 3> streams = {0x100, 0x200, 0x300},
                                uint8_t scalar = 0) {
  static constexpr std::array<std::array<uint16_t, 23>, 3> signatures{{
      {{0x0323, 0x0521, 0x0523, 0x0525, 0x0523, 0x0526, 0x0522, 0x0520,
        0x0522, 0x051f, 0x0521, 0x0524, 0x0525, 0x0527, 0x0526, 0x0527,
        0x0520, 0x051e, 0x051f, 0x051e, 0x0524, 0x0527, 0x0500}},
      {{0x1516, 0x151a, 0x1515, 0x151a, 0x151b, 0x151a, 0x151d, 0x1514,
        0x1517, 0x1516, 0x1518, 0x1515, 0x1519, 0x151b, 0x1519, 0x151c,
        0x1518, 0x151c, 0x1517, 0x151c, 0x151d, 0x151b, 0x1500}},
      {{0x2f0b, 0x2f10, 0x2f0d, 0x2f10, 0x2f11, 0x2f10, 0x2f13, 0x2f0a,
        0x2f0c, 0x2f0b, 0x2f0e, 0x2f0d, 0x2f0f, 0x2f11, 0x2f0f, 0x2f12,
        0x2f0e, 0x2f12, 0x2f0c, 0x2f12, 0x2f13, 0x2f11, 0x2f00}},
  }};
  constexpr uint32_t descriptor = 0x40;
  uint32_t image = data_size == 0xc00 ? 0x800 : 0x900;
  const size_t root_table = 0x20 + data_size + 4, strings = root_table + 8;
  std::vector<uint8_t> bytes(strings + root.size() + 1, 0);
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 8, 1); be32(bytes, 12, 1);
  be32(bytes, 0x20 + descriptor, image);
  bytes[0x20 + descriptor + 4] = 0; bytes[0x20 + descriptor + 5] = 8;
  bytes[0x20 + descriptor + 6] = 0; bytes[0x20 + descriptor + 7] = 8;
  be32(bytes, 0x20 + descriptor + 8, 6);
  be32(bytes, 0x20 + data_size, descriptor);
  be32(bytes, root_table, 0); be32(bytes, root_table + 4, 0);
  std::memcpy(bytes.data() + strings, root.c_str(), root.size() + 1);
  for (size_t stream = 0; stream < signatures.size(); ++stream)
    for (size_t record = 0; record < signatures[stream].size(); ++record)
      be32(bytes, 0x20 + streams[stream] + record * 4,
           ((uint32_t)color << 16) | signatures[stream][record]);
  const uint8_t side_color[] = {0x00, 0x99, 0xff, 0xff, 0xcc, 0xe6};
  std::memcpy(bytes.data() + 0x20 + 0x500, side_color, sizeof side_color);
  bytes[0x20 + 0x700] = scalar;
  return bytes;
}
std::vector<uint8_t> costume_dat(const std::string& root, bool material_animation = true) {
  std::vector<std::string> roots{root + "_Share_joint"};
  if (material_animation) roots.push_back(root + "_Share_matanim_joint");
  return rooted_dat(roots);
}
std::vector<uint8_t> fox_dat() { return costume_dat("PlyFox5KGr"); }
void write_file(const fs::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream file(path, std::ios::binary); file.write((const char*)bytes.data(), bytes.size());
}
std::vector<uint8_t> read_file(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {});
}
std::vector<uint8_t> one_file_zip(const std::string& name, const std::vector<uint8_t>& payload) {
  return stored_zip({{name, payload}});
}
std::vector<uint8_t> png(uint32_t width, uint32_t height) {
  std::vector<uint8_t> bytes = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
                                0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 0, 0, 0, 0, 0};
  be32(bytes, 16, width); be32(bytes, 20, height); return bytes;
}
std::vector<uint8_t> vault_zip(const std::vector<uint8_t>& data, bool bad_second_target = false) {
  auto first = one_file_zip("PlFxGr.dat", data);
  auto second = one_file_zip("PlFxGr.dat", data);
  auto stage_dat = visual_dat(), effect_dat = visual_dat();
  stage_dat.push_back(0); be32(stage_dat, 0, (uint32_t)stage_dat.size());
  stage_dat[0x20 + 0x60] = 2;   // a byte that tells the files apart, past the stage map's own fields
  effect_dat[0x20 + 0x60] = 1;
  auto stage = one_file_zip("GrNBa.dat", stage_dat);
  std::string second_target = bad_second_target ? "PlFxOr" : "PlFxGr";
  std::string metadata =
      "{\"characters\":{\"Fox\":{\"skins\":["
      "{\"id\":\"tom-nook\",\"color\":\"Tom Nook\",\"costume_code\":\"PlFxGr\","
      "\"filename\":\"tom-nook.zip\",\"has_csp\":true,\"has_stock\":true},"
      "{\"id\":\"tom-nook-alt\",\"color\":\"Tom Nook\",\"costume_code\":\"" + second_target +
      "\",\"filename\":\"tom-nook-alt.zip\",\"has_csp\":true,\"has_stock\":true,"
      "\"paired_popo_id\":\"tom-nook\"}],"
      "\"extras\":{\"shine\":[{\"id\":\"purple\",\"name\":\"Purple Shine\","
      "\"model_file\":\"effects/purple.dat\"}]}}},"
      "\"stages\":{\"battlefield\":{\"variants\":[{\"id\":\"night\","
      "\"name\":\"Night Battlefield\",\"filename\":\"night.zip\"}]}}}";
  return stored_zip({
      {"metadata.json", std::vector<uint8_t>(metadata.begin(), metadata.end())},
      {"Fox/tom-nook.zip", first}, {"Fox/tom-nook-alt.zip", second},
      {"Fox/tom-nook_csp.png", png(136, 188)}, {"Fox/tom-nook_stc.png", png(32, 32)},
      {"Fox/tom-nook-alt_csp.png", png(136, 188)}, {"Fox/tom-nook-alt_stc.png", png(32, 32)},
      {"Fox/effects/purple.dat", effect_dat}, {"das/battlefield/night.zip", stage},
  });
}
std::vector<uint8_t> malformed_metadata_vault(const std::vector<uint8_t>& data) {
  auto nested = one_file_zip("PlFxGr.dat", data);
  std::string metadata =
      "{\"characters\":{\"Fox\":{\"skins\":[{\"id\":\"bad-type\","
      "\"color\":\"Bad Type\",\"costume_code\":\"PlFxGr\",\"filename\":\"bad.zip\","
      "\"has_csp\":\"yes\"}]}}}";
  return stored_zip({{"metadata.json", std::vector<uint8_t>(metadata.begin(), metadata.end())},
                     {"Fox/bad.zip", nested}});
}
std::vector<uint8_t> one_file_fst(uint32_t start, uint32_t original_size,
                                  const std::string& name = "PlFxGr.dat") {
  std::vector<uint8_t> fst(24 + name.size() + 1, 0);
  be32(fst, 0, 0x01000000); be32(fst, 4, 0); be32(fst, 8, 2);
  be32(fst, 12, 0); be32(fst, 16, start); be32(fst, 20, original_size);
  std::memcpy(fst.data() + 24, name.c_str(), name.size() + 1);
  return fst;
}
uint32_t read_be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
// Two files in the root directory. Their length fields are at offsets 20 and 32.
std::vector<uint8_t> two_file_fst(const std::string& first, uint32_t first_start, uint32_t first_size,
                                  const std::string& second, uint32_t second_start, uint32_t second_size) {
  std::vector<uint8_t> fst(36 + first.size() + 1 + second.size() + 1, 0);
  be32(fst, 0, 0x01000000); be32(fst, 4, 0); be32(fst, 8, 3);
  be32(fst, 12, 0); be32(fst, 16, first_start); be32(fst, 20, first_size);
  be32(fst, 24, (uint32_t)first.size() + 1); be32(fst, 28, second_start); be32(fst, 32, second_size);
  std::memcpy(fst.data() + 36, first.c_str(), first.size() + 1);
  std::memcpy(fst.data() + 36 + first.size() + 1, second.c_str(), second.size() + 1);
  return fst;
}
}

// A three-joint skeleton (root, child, child's sibling) under a _Share_joint root. Every pointer
// has its relocation entry, as in a real archive: that entry, not the value, makes it a pointer.
// child_at_zero stores the child at data offset 0 (the root moves to 0x40), so the root's child
// pointer has the value 0. sibling_as_child hangs joint 2 under joint 1 instead of beside it: the
// same number of joints in a different shape. drop_child_relocation leaves the root's child
// pointer out of the relocation table, which makes it no pointer at all. padding adds unused bytes
// after the joints: a longer file with the same skeleton. constraint gives joint 1 a constraint (robj,
// +0x3C; here pointing at joint 2's bytes, which only the pointer's presence is checked by).
std::vector<uint8_t> skeleton_dat(uint32_t root_flags, float child_y, bool extra_joint,
                                  const std::string& name = "PlyFox5K_Share_joint",
                                  bool child_at_zero = false, bool sibling_as_child = false,
                                  bool drop_child_relocation = false, uint32_t padding = 0, bool constraint = false) {
  const uint32_t joints = extra_joint ? 4 : 3, data = joints * 0x40 + padding;
  const uint32_t at[4] = {child_at_zero ? 0x40u : 0u, child_at_zero ? 0u : 0x40u, 0x80u, 0xC0u};
  std::vector<uint32_t> relocations;
  std::vector<uint8_t> out(0x20 + data, 0);
  auto joint = [&](uint32_t index) { return (size_t)0x20 + at[index]; };
  auto point = [&](uint32_t from, uint32_t field, uint32_t to, bool relocate = true) {
    be32(out, joint(from) + field, at[to]);
    if (relocate) relocations.push_back(at[from] + field);
  };
  be32(out, joint(0) + 4, root_flags);
  point(0, 8, 1, !drop_child_relocation);            // child: joint 1
  point(1, sibling_as_child ? 8 : 12, 2);            // next (or child): joint 2
  if (extra_joint) point(2, 8, 3);                   // joint 2 gains a child
  if (constraint) point(1, 0x3C, 2);                 // joint 1's constraint
  uint32_t bits; std::memcpy(&bits, &child_y, 4); be32(out, joint(1) + 0x30, bits);
  for (uint32_t i = 0; i < joints; ++i) { float one = 1.0f; std::memcpy(&bits, &one, 4);
    be32(out, joint(i) + 0x20, bits); be32(out, joint(i) + 0x24, bits); be32(out, joint(i) + 0x28, bits); }
  const size_t table = out.size(), root = table + relocations.size() * 4;
  out.resize(root + 8 + name.size() + 1, 0);
  for (size_t i = 0; i < relocations.size(); ++i) be32(out, table + i * 4, relocations[i]);
  be32(out, 0, (uint32_t)out.size()); be32(out, 4, data); be32(out, 8, (uint32_t)relocations.size()); be32(out, 12, 1);
  be32(out, root, at[0]); be32(out, root + 4, 0);
  std::memcpy(out.data() + root + 8, name.c_str(), name.size() + 1);
  return out;
}

// m-ex's published MxDt costume tables and mexSelectChr portrait layout. Use a non-retail stride,
// reduced non-block-aligned portraits, and palette keys independent of the image keys.
std::vector<uint8_t> fixture_archive(std::vector<uint8_t> out, const std::vector<uint32_t>& pointers, const std::string& name) {
  const uint32_t size = (uint32_t)out.size() - 32;
  const size_t table = out.size();
  out.resize(table + pointers.size() * 4 + 8 + name.size() + 1);
  be32(out, 0, (uint32_t)out.size()); be32(out, 4, size); be32(out, 8, (uint32_t)pointers.size()); be32(out, 12, 1);
  for (size_t i = 0; i < pointers.size(); ++i) be32(out, table + i * 4, pointers[i]);
  const size_t root = table + pointers.size() * 4;
  be32(out, root, 0); be32(out, root + 4, 0);
  std::memcpy(out.data() + root + 8, name.c_str(), name.size() + 1);
  return out;
}

std::vector<uint8_t> pause_screen_dat(bool no_hud = false) {
  std::vector<uint8_t> out(32 + 0x600);
  std::vector<uint32_t> pointers;
  auto point = [&](uint32_t at, uint32_t to) { be32(out, 32 + at, to); pointers.push_back(at); };
  point(0, 0x20); point(0x20, 0x40); point(0x40, 0x100);
  for (uint32_t i = 0; i < 12; ++i) {
    const uint32_t at = 0x100 + i * 64;
    if (i < 2) point(at + 8, at + 64);
    else if (i < 11) point(at + 12, at + 64);
    be32(out, 32 + at + 4, no_hud ? 0x10 : 0);
  }
  point(0x60, 0x420); point(0x420, 0x500);
  be32(out, 32 + 0x424, 0x00080008);  // an 8x8 I4 label texture
  return fixture_archive(std::move(out), pointers, "ScGamPause_scene_data");
}

// The same three joints with a mesh on the root: one display object, one envelope polygon object,
// one envelope that blends joint 1 and joint 2 with `weight` each. Joint 1 always has an inverse
// bind matrix; joint 2 has one only when `bound`. The game asserts on a blended joint without one.
// With `stage` the same tree is a stage's one model: a "map_head" root whose model list (0x34 bytes
// an entry, the joint tree first) names it.
std::vector<uint8_t> envelope_dat(bool bound, float weight = 0.5f, bool stage = false) {
  const std::string name = stage ? "map_head" : "PlyFox5K_Share_joint";
  const uint32_t head = 0x140, models = 0x160;
  // After the fixture's own parts: the display object's material and its colors, and the mesh's
  // vertex descriptor list (a direct position, then the end mark). A model has all three
  // (model_check.h refuses a display object without a material and a mesh without descriptors).
  const uint32_t more = stage ? 0x1A0 : 0x138, mobj = more, colors = more + 0x18, verts = more + 0x2C;
  const uint32_t data = more + 0x4C, dobj = 0xC0, pobj = 0xD0, list = 0xE8, descs = 0xF0, matrix = 0x108;
  std::vector<uint32_t> relocations;
  std::vector<uint8_t> out(0x20 + data, 0);
  auto point = [&](uint32_t slot, uint32_t to) { be32(out, (size_t)0x20 + slot, to); relocations.push_back(slot); };
  uint32_t bits; std::memcpy(&bits, &weight, 4);
  be32(out, 0x20 + 4, 0x2);
  point(0x08, 0x40); point(0x40 + 0x0C, 0x80);       // root's child, the child's sibling
  point(0x10, dobj); point(dobj + 0x0C, pobj);       // root's mesh
  point(dobj + 0x08, mobj); point(mobj + 0x0C, colors);
  point(pobj + 0x08, verts);
  be32(out, 0x20 + verts, 9); be32(out, 0x20 + verts + 4, 1); be32(out, 0x20 + verts + 8, 1); be32(out, 0x20 + verts + 0x0C, 4);
  be32(out, 0x20 + verts + 0x18, 0xFF);
  out[0x20 + pobj + 0x0C] = 0x20;                    // polygon flags: envelope type
  point(pobj + 0x14, list); point(list, descs);      // one envelope; the slot after it is no pointer
  point(descs, 0x40); be32(out, 0x20 + descs + 4, bits);
  point(descs + 8, 0x80); be32(out, 0x20 + descs + 12, bits);
  point(0x40 + 0x38, matrix);
  if (bound) point(0x80 + 0x38, matrix);
  if (stage) { point(head + 8, models); be32(out, 0x20 + head + 0x0C, 1); point(models, 0); }
  const size_t table = out.size(), root = table + relocations.size() * 4;
  out.resize(root + 8 + name.size() + 1, 0);
  for (size_t i = 0; i < relocations.size(); ++i) be32(out, table + i * 4, relocations[i]);
  be32(out, 0, (uint32_t)out.size()); be32(out, 4, data); be32(out, 8, (uint32_t)relocations.size()); be32(out, 12, 1);
  be32(out, root, stage ? head : 0); be32(out, root + 4, 0);
  std::memcpy(out.data() + root + 8, name.c_str(), name.size() + 1);
  return out;
}

// Where a bank's samples start, and its first sample byte.

// A disc table with the sound folders: audio/<bank> (Japanese), audio/us/<bank> (English), then
// files in the root. Entry numbers: 2 the Japanese bank, 4 the English one, 5 and up the root files.
struct TableFile { std::string name; uint32_t start, size; };
std::vector<uint8_t> audio_fst(const std::string& bank, uint32_t jp_start, uint32_t jp_size,
                               uint32_t us_start, uint32_t us_size, const std::vector<TableFile>& root_files) {
  const uint32_t entries = 5 + (uint32_t)root_files.size();
  std::string names;
  auto name = [&](const std::string& text) { const uint32_t at = (uint32_t)names.size(); names += text; names.push_back('\0'); return at; };
  std::vector<uint8_t> fst(entries * 12, 0);
  be32(fst, 0, 0x01000000); be32(fst, 8, entries);
  be32(fst, 12, 0x01000000 | name("audio")); be32(fst, 16, 0); be32(fst, 20, 5);
  const uint32_t bank_name = name(bank);
  be32(fst, 24, bank_name); be32(fst, 28, jp_start); be32(fst, 32, jp_size);
  be32(fst, 36, 0x01000000 | name("us")); be32(fst, 40, 1); be32(fst, 44, 5);
  be32(fst, 48, bank_name); be32(fst, 52, us_start); be32(fst, 56, us_size);
  for (size_t i = 0; i < root_files.size(); ++i) {
    const size_t at = 60 + i * 12;
    be32(fst, at, name(root_files[i].name)); be32(fst, at + 4, root_files[i].start); be32(fst, at + 8, root_files[i].size);
  }
  fst.insert(fst.end(), names.begin(), names.end());
  return fst;
}

void test_structure_checks() {
  using namespace host::cosmetics::testing;
  std::string why;
  // Voice banks must stay within the supported rates and table bounds.
  const auto bank = sound_bank(2, 0, {1}, 0x11);
  check(parse_bank(bank, &why), "a valid bank is accepted");
  auto slow = bank; be32(slow, 0x10 + 4, 3999);
  check(!parse_bank(slow, &why),
        "a sound at 3999 Hz is refused");
  auto fast = bank; be32(fast, 0x10 + 4, 48001);
  check(!parse_bank(fast, &why), "a sound at 48001 Hz is refused");
  auto many = bank; be32(many, 8, 3);
  check(!parse_bank(many, &why), "an announcer bank counting a sound too many is refused");
  // An offline costume against the disc's standard costume of its slot.
  const auto three = skeleton_dat(0x2, 5.0f, false), four = skeleton_dat(0x2, 5.0f, true);
  check(costume_structure_safe(three, &three, &why), "a costume with the standard's joints passes");
  check(costume_structure_safe(four, &three, &why), "a costume with a joint more than the standard passes offline");
  check(!costume_structure_safe(three, &four, &why) && why.find("joints") != std::string::npos,
        "a costume with a joint fewer than the standard is refused (the game stops on it)");
  check(costume_structure_safe(four, nullptr, &why), "with no standard costume, a few joints pass");
  // An offline stage.
  const auto stage = envelope_dat(true, 0.5f, true);
  check(stage_structure_safe(stage, &why), "a whole stage passes");
  auto stage_particle = stage; be32(stage_particle, 0x20 + 4, 0x22);   // the model's root: a particle joint with a list
  check(!stage_structure_safe(stage_particle, &why), "a stage model with a particle joint is refused");
}

int main(int argc, char** argv) {
  test_fighter_sound_overlay();
  test_structure_checks();
  wchar_t temp_root[MAX_PATH]; GetTempPathW(MAX_PATH, temp_root);
  fs::path folder = fs::path(temp_root) /
      (L"melee-cosmetic-test-" + std::to_wstring(GetCurrentProcessId()));
  std::error_code ec; fs::remove_all(folder, ec); fs::create_directories(folder, ec);
  check(!ec, "create temporary directory");

  if (argc == 3 && std::string(argv[1]) == "--retail-structure") {
    struct Disc {
      std::ifstream in;
      std::map<std::string, std::pair<uint32_t, uint32_t>> files;
      std::vector<uint8_t> read_at(uint64_t at, uint32_t size) {
        std::vector<uint8_t> out(size);
        in.seekg((std::streamoff)at);
        in.read((char*)out.data(), size);
        return out;
      }
      explicit Disc(const char* path) : in(fs::u8path(path), std::ios::binary) {
        const auto head = read_at(0x424, 8);
        const auto fst = read_at(read_be32(head.data()), read_be32(head.data() + 4));
        const uint32_t entries = read_be32(fst.data() + 8);
        std::vector<std::pair<uint32_t, std::string>> folders{{entries, ""}};
        for (uint32_t i = 1; i < entries; ++i) {
          while (i >= folders.back().first) folders.pop_back();
          const uint8_t* e = fst.data() + (size_t)i * 12;
          const std::string name((const char*)fst.data() + (size_t)entries * 12 + (read_be32(e) & 0xFFFFFF));
          if (e[0] & 1) folders.push_back({read_be32(e + 8), folders.back().second + name + "/"});
          else files[folders.back().second + name] = {read_be32(e + 4), read_be32(e + 8)};
        }
      }
    };
    Disc disc(argv[2]);
    const auto& files = disc.files;
    auto read_at = [&](uint64_t at, uint32_t size) { return disc.read_at(at, size); };
    size_t costumes = 0, stages = 0, failed_files = 0;
    std::string why;
    for (const auto& [path, at] : files) {
      const std::string base = path.substr(path.find_last_of('/') + 1);
      const bool costume = base.size() == 10 && base.compare(0, 2, "Pl") == 0 && base.compare(6, 4, ".dat") == 0;
      const bool stage = base.compare(0, 2, "Gr") == 0 && (base.find(".dat") != std::string::npos || base.find(".usd") != std::string::npos);
      if (!costume && !stage) continue;
      const auto bytes = read_at(at.first, at.second);
      bool ok = true;
      if (costume) {
        const auto inspected = host::cosmetics::testing::inspect_dat(bytes);
        if (!inspected.ok || inspected.character.empty()) continue;   // not a costume (PlXxAJ.dat, ...)
        ++costumes;
        ok = host::cosmetics::testing::costume_structure_safe(bytes, &bytes, &why);
      }
      if (stage) { ++stages; ok = host::cosmetics::testing::stage_structure_safe(bytes, &why); }
      if (!ok) { ++failed_files; std::printf("FAIL %s: %s\n", path.c_str(), why.c_str()); }
    }
    std::printf("retail structure: %zu costumes, %zu stage files; %zu fail\n", costumes, stages,
                failed_files);
    fs::remove_all(folder, ec);
    return failed_files || !costumes || !stages ? 1 : 0;
  }

  if (argc == 3 && std::string(argv[1]) == "--pause-pack") {
    host::cosmetics::configure((folder / L"settings.ini").string());
    const auto imported = host::cosmetics::import_file(argv[2]);
    const auto assets = host::cosmetics::assets();
    check(imported.ok && assets.size() == 2, "real supplied pause ZIP imports both styles");
    for (const auto& asset : assets)
      check(asset.kind == "pause_screen" && asset.available && asset.target_path == "GmPause.usd",
            "real pause archive has a valid pause-screen identity");
    if (failures) return 1;
    std::puts("real minimal pause pack passed");
    return 0;
  }

  if (argc == 5 && std::string(argv[1]) == "--prepare-stage") {
    host::cosmetics::configure(argv[3]);
    const auto imported = fs::u8path(argv[2]).extension() == ".dat" ?
        host::cosmetics::import_stage_dat(argv[2], "GrNBa.dat") : host::cosmetics::import_file(argv[2]);
    bool ok = imported.ok;
    g_disc_target = "GrNBa.dat"; g_disc_bytes = read_file(fs::u8path(argv[4]));
    std::string error;
    bool selected = false;
    for (const auto& asset : host::cosmetics::assets()) {
      if (asset.kind != "stage_visual" || asset.target_path != g_disc_target) continue;
      std::printf("stage=%s available=%d target=%s\n", asset.name.c_str(), asset.available, asset.target_path.c_str());
      selected = asset.available && host::cosmetics::select_variant(asset.target_path, asset.id, &error);
      break;
    }
    ok &= selected && !g_disc_bytes.empty();
    if (ok) {
      auto fst = one_file_fst(0, (uint32_t)g_disc_bytes.size(), "GrNBa.dat");
      host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
      std::vector<uint8_t> served(read_be32(fst.data() + 20));
      ok = host::cosmetics::read(0, 0, served.data(), (uint32_t)served.size()) == host::cosmetics::OverrideRead::Success;
      std::printf("stage_runtime=%s bytes=%zu imported=%s error=%s\n", ok ? "active" : "failed", served.size(), imported.message.c_str(), error.c_str());
    } else std::printf("stage_runtime=failed imported=%s error=%s\n", imported.message.c_str(), error.c_str());
    fs::remove_all(folder, ec);
    return ok ? 0 : 1;
  }

  if (argc == 5 && std::string(argv[1]) == "--effect") {
    auto clean = read_file(fs::u8path(argv[3]));
    auto candidate = read_file(fs::u8path(argv[4]));
    std::vector<uint8_t> runtime;
    std::string classification, error;
    bool ok = !clean.empty() && !candidate.empty() &&
        host::cosmetics::testing::materialize_effect_dat(
            argv[2], clean, candidate, &runtime, &classification, &error);
    std::printf("effect_runtime=%s target=%s clean=%zu candidate=%zu runtime=%zu\n%s%s%s\n",
                ok ? "active" : "failed", argv[2], clean.size(), candidate.size(), runtime.size(),
                ok ? "classification=" : "error=", ok ? classification.c_str() : error.c_str(),
                ok ? "" : (clean.empty() || candidate.empty() ? " (input missing)" : ""));
    fs::remove_all(folder, ec);
    return ok ? 0 : 1;
  }

  if (argc == 5 && std::string(argv[1]) == "--prepare-effects") {
    host::cosmetics::configure(fs::u8path(argv[3]).string());
    auto imported = host::cosmetics::import_file(argv[2]);
    std::map<std::string, bool> selected;
    bool ok = imported.ok;
    for (const auto& asset : host::cosmetics::assets()) {
      if (asset.kind == "effect_visual") continue;
      std::string error;
      if (!host::cosmetics::disable_target(asset.target_path, &error)) {
        std::fprintf(stderr, "%s: %s\n", asset.target_path.c_str(), error.c_str());
        ok = false;
      }
    }
    for (const auto& asset : host::cosmetics::assets()) {
      if (asset.kind != "effect_visual" || selected[asset.target_path]) continue;
      g_disc_target = asset.target_path;
      g_disc_bytes = read_file(fs::u8path(argv[4]) / fs::u8path(asset.target_path));
      std::string error;
      if (g_disc_bytes.empty() ||
          !host::cosmetics::select_variant(asset.target_path, asset.id, &error)) {
        std::fprintf(stderr, "%s: %s\n", asset.target_path.c_str(),
                     g_disc_bytes.empty() ? "clean resource missing" : error.c_str());
        ok = false;
        continue;
      }
      selected[asset.target_path] = true;
      std::printf("selected %s | %s | %s\n", asset.target_path.c_str(),
                  asset.name.c_str(), asset.availability_message.c_str());
    }
    g_disc_target.clear(); g_disc_bytes.clear();
    std::printf("prepared_effect_targets=%zu catalog_assets=%zu\n",
                selected.size(), host::cosmetics::assets().size());
    fs::remove_all(folder, ec);
    return ok && selected.size() == 4 ? 0 : 1;
  }

  if (argc == 3 && (std::string(argv[1]) == "--vault" ||
                    std::string(argv[1]) == "--vault-stage")) {
    const bool stage_mode = std::string(argv[1]) == "--vault-stage";
    host::cosmetics::configure((folder / L"port-settings.ini").string());
    auto imported = host::cosmetics::import_file(argv[2]);
    auto catalog = host::cosmetics::assets();
    size_t fox = 0;
    for (const auto& asset : catalog) if (asset.character == "Fox") ++fox;
    std::printf("%s\nvariants=%zu fox=%zu\n", imported.message.c_str(), catalog.size(), fox);
    bool stage_ok = true;
    if (stage_mode && imported.ok) {
      auto stage = std::find_if(catalog.begin(), catalog.end(), [](const auto& asset) {
        return asset.kind == "stage_visual";
      });
      std::string stage_error;
      stage_ok = stage != catalog.end() &&
          host::cosmetics::select_variant(stage->target_path, stage->id, &stage_error);
      if (stage_ok) {
        auto fst = one_file_fst(0x00234000, 1, stage->target_path);
        host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
        stage_ok = read_be32(fst.data() + 20) > 1;
      }
      std::printf("stage_runtime=%s%s%s\n", stage_ok ? "active" : "failed",
                  stage_error.empty() ? "" : " error=", stage_error.c_str());
    }
    fs::remove_all(folder, ec);
    return imported.ok && stage_ok ? 0 : 1;
  }

  {
    const fs::path sound_root = folder / L"fighter-sound-import";
    const auto clean = fighter_sound_dat(false), mod = fighter_sound_dat(true);
    fs::create_directories(sound_root, ec);
    g_disc_table.clear();
    g_disc_bytes = clean;
    g_disc_table["PlCa.dat"] = {0, (uint32_t)clean.size()};
    host::cosmetics::configure((sound_root / L"port-settings.ini").string());
    const fs::path source = sound_root / L"PlCa.dat";
    write_file(source, mod);
    const auto imported = host::cosmetics::import_file(source.string());
    const auto catalog = host::cosmetics::assets();
    const auto asset = std::find_if(catalog.begin(), catalog.end(), [](const auto& item) {
      return item.kind == "fighter_sound" && item.target_path == "PlCa.dat" &&
             item.character == "Captain Falcon" && item.selected;
    });
    check(imported.ok && asset != catalog.end(), "fighter DAT import is cataloged and selected as move sounds");
    auto fst = one_file_fst(0, (uint32_t)clean.size(), "PlCa.dat");
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    const uint32_t served_size = read_be32(fst.data() + 20);
    std::vector<uint8_t> served(served_size);
    const auto result = host::cosmetics::read(0, 0, served.data(), served_size);
    const size_t script = 0x20 + 0x100 + 318 * 0x18;
    check(result == host::cosmetics::OverrideRead::Success &&
          read_be32(served.data() + script + 4) == 0x12345678 &&
          read_be32(served.data() + script + 28) == 0x2468ACE5,
          "selected move sounds are served from the imported fighter DAT");
    check(read_be32(served.data() + script + 16) == 0xABCDEF01,
          "fighter DAT import leaves gameplay values from the clean game archive");

    g_disc_table.clear();
    g_disc_bytes.clear();
  }

  const auto dat = fox_dat();
  {
    const auto vanilla = skeleton_dat(0x2, 5.0f, false);
    std::string why;
    check(host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2 | 0x10 | 0x40000, 5.0f, false), &why),
          "costume skeleton: drawing-only joint flags may differ");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.5f, false), &why),
          "costume skeleton: a moved bone keeps the costume offline");
    check(host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2 | 0x8, 5.0f, false), &why),
          "costume skeleton: the classical scaling flag may differ (animations set it themselves)");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2 | 0x20000, 5.0f, false), &why),
          "costume skeleton: a transform flag change keeps the costume offline");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.0f, true), &why),
          "costume skeleton: an extra joint keeps the costume offline");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, fox_dat(), &why),
          "costume skeleton: a different tree is refused");
    using host::cosmetics::online_reason_short;
    const std::string name = "PlyFox5K_Share_joint";
    // A pointer is an offset into the data block, so the value 0 points at the joint stored first.
    check(host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.0f, false, name, true), &why) &&
              why == "3 joints match",
          "costume skeleton: a child joint stored at data offset 0 is a joint");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.0f, false, name, false, true), &why) &&
              online_reason_short(why) == "bone 2: shape differs",
          "costume skeleton: a missing joint against a present one names the bone");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.0f, false, name, true, false, true), &why) &&
              online_reason_short(why) == "bone count differs (1 instead of 3)",
          "costume skeleton: a value with no relocation entry is not a pointer");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.5f, false), &why) &&
              online_reason_short(why) == "bone 1: rest pose differs (moved)",
          "costume skeleton: a moved bone is named and said to have moved");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2 | 0x20000, 5.0f, false), &why) &&
              online_reason_short(why) == "bone 0: settings differ",
          "costume skeleton: a transform flag change names the bone");
    check(!host::cosmetics::testing::costume_skeleton_matches(vanilla, skeleton_dat(0x2, 5.0f, true), &why) &&
              online_reason_short(why) == "bone count differs (4 instead of 3)",
          "costume skeleton: a different joint count gives both counts");
    using host::cosmetics::costume_draw_safe;
    check(costume_draw_safe(envelope_dat(true), &why), "costume mesh: blended bones with bind matrices are drawn");
    // A stage's models are drawn by the same code: the same defect in a stage file is refused too.
    using host::cosmetics::stage_draw_safe;
    check(online_reason_short("stage joint hierarchy differs; incomplete visual conversion (19 of the skin's 54 meshes retained); using the standard stage online") ==
              "incomplete visual conversion (19 of the skin's 54 meshes retained); using the standard stage online",
          "stage conversion: missing geometry is explained in the Mods tab");
    check(stage_draw_safe(envelope_dat(true, 0.5f, true), &why), "stage mesh: blended bones with bind matrices are drawn");
    check(!stage_draw_safe(envelope_dat(false, 0.5f, true), &why) && why.find("no bind matrix") != std::string::npos,
          "stage mesh: a blended bone without a bind matrix is refused");
    check(stage_draw_safe(envelope_dat(false, 1.0f, true), &why), "stage mesh: a whole-weight bone needs no bind matrix");
    check(stage_draw_safe(envelope_dat(false), &why) && stage_draw_safe(std::vector<uint8_t>(64, 0xFF), &why),
          "stage mesh: a file with no map_head, or a broken one, is another check's to refuse");
    check(!costume_draw_safe(envelope_dat(false), &why) &&
              why == "A mesh is skinned to bone 2, which has no bind matrix: the game would stop when it is drawn.",
          "costume mesh: a blended bone without a bind matrix refuses the costume and names the bone");
    check(costume_draw_safe(envelope_dat(false, 1.0f), &why),
          "costume mesh: a full-weight envelope takes the game's unchecked path and is left alone");
    check(costume_draw_safe(vanilla, &why) && costume_draw_safe(fox_dat(), &why),
          "costume mesh: a file with no envelope mesh, or no skeleton root, is not refused");
  }
  auto inspected = host::cosmetics::testing::inspect_dat(dat);
  check(inspected.ok, "synthetic Fox DAT validates");
  check(inspected.target_path == "PlFxGr.dat", "green Fox roots map to PlFxGr.dat");
  auto marth = host::cosmetics::testing::inspect_dat(costume_dat("PlyMars5KWh"));
  check(marth.ok && marth.target_path == "PlMsWh.dat" && marth.character == "Marth",
        "non-Fox stock costume identity is resolved from roots");
  auto falcon = host::cosmetics::testing::inspect_dat(costume_dat("PlyCaptain5KBu", false));
  check(falcon.ok && falcon.target_path == "PlCaBu.dat",
        "observed joint-only costume DAT is accepted without trusting its filename");
  check(!host::cosmetics::testing::inspect_dat(costume_dat("PlyFox5KRe")).ok,
        "nonexistent additional Fox costume slot is rejected");
  check(!host::cosmetics::testing::inspect_dat(rooted_dat(
            {"PlyFox5KGr_Share_joint", "PlyMars5K_Share_joint"})).ok,
        "conflicting costume identities are rejected");
  auto bad_relocation = dat;
  const size_t relocation_table = 0x20 + read_be32(dat.data() + 4);
  bad_relocation.insert(bad_relocation.begin() + relocation_table, 4, 0);
  be32(bad_relocation, 0, (uint32_t)bad_relocation.size());
  be32(bad_relocation, 8, 1);
  be32(bad_relocation, relocation_table, 0x21);
  check(!host::cosmetics::testing::inspect_dat(bad_relocation).ok,
        "unaligned relocation entry is rejected");
  auto clean_visual = visual_dat(), changed_visual = clean_visual, changed_palette = clean_visual,
       changed_scalar = clean_visual;
  changed_visual[0x20 + 0x200] = 0x7f;
  changed_palette[0x20 + 0x380] = 0x6e;
  changed_scalar[0x20 + 0x60] = 1;
  std::string visual_error;
  check(host::cosmetics::testing::visual_dat_only(clean_visual, changed_visual, &visual_error),
        "visual DAT accepts changes confined to validated GX image payloads");
  check(host::cosmetics::testing::visual_dat_only(clean_visual, changed_palette, &visual_error),
        "visual DAT accepts anchored and bounded GX palette payloads");
  check(!host::cosmetics::testing::visual_dat_only(clean_visual, changed_scalar, &visual_error) &&
        visual_error.find("non-texture") != std::string::npos,
        "visual DAT rejects scalar, collision, hazard, or parameter bytes");
  check(!host::cosmetics::testing::visual_dat_only(clean_visual, clean_visual, &visual_error),
        "identical DAT is not treated as a cosmetic variant");

  std::vector<uint8_t> effect_runtime;
  std::string effect_classification;
  auto dedicated_clean = effect_dat("effFoxDataTable");
  auto dedicated_candidate = effect_dat("effFoxDataTable", 0xfc00, 0xc00,
                                        {0x100, 0x200, 0x300}, 7);
  check(host::cosmetics::testing::materialize_effect_dat(
            "EfFxData.dat", dedicated_clean, dedicated_candidate, &effect_runtime,
            &effect_classification, &visual_error) && effect_runtime == dedicated_candidate,
        "dedicated Fox effect archive accepts bounded effect-animation changes");
  auto mario_clean = effect_dat("effMarioDataTable");
  auto mario_candidate = effect_dat("effMarioDataTable", 0xfc00, 0xc00, {0x100, 0x200, 0x300}, 7);
  check(host::cosmetics::testing::materialize_effect_dat(
            "EfMrData.dat", mario_clean, mario_candidate, &effect_runtime,
            &effect_classification, &visual_error) && effect_runtime == mario_candidate,
        "Mario effect archive (fireball) accepts a full replacement with the same root");
  auto falco_clean = effect_dat("effFalcoDataTable");
  auto falco_candidate = effect_dat("effFalcoDataTable", 0xfc00, 0xc00, {0x100, 0x200, 0x300}, 7);
  check(host::cosmetics::testing::materialize_effect_dat(
            "EfFcData.dat", falco_clean, falco_candidate, &effect_runtime,
            &effect_classification, &visual_error),
        "Falco effect archive (shine) is a supported target");
  check(!host::cosmetics::testing::materialize_effect_dat(
            "EfMrData.dat", mario_clean, falco_candidate, &effect_runtime,
            &effect_classification, &visual_error),
        "effect archive with another fighter's root is refused");
  auto mario_base = effect_dat("ftDataMario");
  auto mario_base_changed = effect_dat("ftDataMario", 0xa50f);
  check(!host::cosmetics::testing::materialize_effect_dat(
            "PlMr.dat", mario_base, mario_base_changed, &effect_runtime,
            &effect_classification, &visual_error),
        "fighter base archive outside Fox and Falco takes textures only");
  auto common_effect_clean = effect_dat("effCommonDataTable");
  auto common_effect_candidate = effect_dat("effCommonDataTable", 0xfc00, 0xc00,
                                            {0x100, 0x200, 0x300}, 7);
  check(!host::cosmetics::testing::materialize_effect_dat(
            "EfCoData.dat", common_effect_clean, common_effect_candidate, &effect_runtime,
            &effect_classification, &visual_error),
        "common effect archive rejects changes outside validated texture payloads");
  auto fox_effect_clean = effect_dat("ftDataFox");
  auto fox_effect_candidate = effect_dat("ftDataFox", 0xa50f);
  const uint8_t purple_side[] = {0xff, 0xff, 0xff, 0xff, 0xa1, 0x00};
  std::memcpy(fox_effect_candidate.data() + 0x20 + 0x500, purple_side, sizeof purple_side);
  check(host::cosmetics::testing::materialize_effect_dat(
            "PlFx.dat", fox_effect_clean, fox_effect_candidate, &effect_runtime,
            &effect_classification, &visual_error) && effect_runtime == fox_effect_candidate,
        "Fox fighter archive accepts only verified particle and side-B color fields");
  fox_effect_candidate[0x20 + 0x700] = 1;
  check(!host::cosmetics::testing::materialize_effect_dat(
            "PlFx.dat", fox_effect_clean, fox_effect_candidate, &effect_runtime,
            &effect_classification, &visual_error),
        "Fox fighter archive rejects changes outside verified effect-color fields");
  auto falco_effect_clean = effect_dat("ftDataFalco");
  auto falco_effect_candidate = effect_dat("ftDataFalco", 0x0f0f, 0xd00,
                                           {0x180, 0x280, 0x380}, 9);
  check(host::cosmetics::testing::materialize_effect_dat(
            "PlFc.dat", falco_effect_clean, falco_effect_candidate, &effect_runtime,
            &effect_classification, &visual_error) &&
            effect_runtime.size() == falco_effect_clean.size() &&
            effect_runtime[0x20 + 0x700] == 0 &&
            read_be32(effect_runtime.data() + 0x20 + 0x100) == 0x0f0f0323,
        "repacked Falco archive contributes only laser-color streams to clean fighter data");

  fs::path dat_path = folder / L"Tom Nook.dat"; write_file(dat_path, dat);
  host::cosmetics::configure((folder / L"port-settings.ini").string());
  auto imported = host::cosmetics::import_file(dat_path.string());
  check(imported.ok && !imported.already_present, "direct DAT imports");
  check(fs::exists(folder / L"CosmeticMods" / L"state.json"),
        "catalog and profile publish through one canonical atomic state file");
  check(host::cosmetics::assets().size() == 1 && host::cosmetics::assets()[0].selected,
        "import selects a persistent variant");
  auto repeated = host::cosmetics::import_file(dat_path.string());
  check(repeated.ok && repeated.already_present && host::cosmetics::assets().size() == 1,
        "repeated import is idempotent");
  host::cosmetics::configure((folder / L"port-settings.ini").string());
  check(host::cosmetics::assets().size() == 1 && host::cosmetics::assets()[0].selected,
        "catalog and selection reload from disk");

  const std::string first_id = host::cosmetics::assets()[0].id;
  std::string error;
  check(host::cosmetics::disable_target("PlFxGr.dat", &error),
        "per-slot Vanilla choice is saved");
  host::cosmetics::configure((folder / L"port-settings.ini").string());
  auto vanilla_refresh = host::cosmetics::import_file(dat_path.string());
  check(vanilla_refresh.ok && !host::cosmetics::assets()[0].selected,
        "re-import does not override an explicit per-slot Vanilla choice");
  check(host::cosmetics::select_variant("PlFxGr.dat", first_id, &error),
        "variant can be reselected after explicit Vanilla");
  auto alternate_dat = dat; alternate_dat[0x20] = 1;
  fs::path alternate_path = folder / L"Alternate green Fox.dat"; write_file(alternate_path, alternate_dat);
  auto alternate = host::cosmetics::import_file(alternate_path.string());
  auto variants = host::cosmetics::assets();
  check(alternate.ok && variants.size() == 2, "second variant for one slot imports");
  check(variants[0].id == first_id && variants[0].selected && !variants[1].selected,
        "multiple variants preserve the current deterministic selection");

  host::cosmetics::freeze_for_online_session();
  check(!host::cosmetics::select_variant("PlFxGr.dat", alternate.asset_id, &error) &&
        error.find("frozen") != std::string::npos,
        "profile mutation is blocked while the online-session hook is frozen");
  check(!host::cosmetics::import_file(dat_path.string()).ok,
        "imports are rejected before reading while the online profile is frozen");
  host::cosmetics::thaw_after_online_session();
  check(host::cosmetics::select_variant("PlFxGr.dat", alternate.asset_id, &error),
        "profile mutation resumes after the online-session hook thaws");

  fs::remove(folder / L"CosmeticMods" / L"assets" / fs::u8path(alternate.asset_id) /
             L"PlFxGr.dat", ec);
  auto missing_fst = one_file_fst(0x00123300, 0x10000);
  host::cosmetics::apply_to_fst(missing_fst.data(), (uint32_t)missing_fst.size());
  check(read_be32(missing_fst.data() + 20) == 0x10000 &&
        host::cosmetics::session_profile().active_assets == 0,
        "missing selected asset fails safely to the vanilla FST file");
  check(host::cosmetics::refresh_catalog(&error), "catalog refresh validates stored assets");
  variants = host::cosmetics::assets();
  check(!variants[1].available && !variants[0].selected && !variants[1].selected,
        "refresh marks the missing variant unavailable and persists Vanilla fallback");
  auto repaired = host::cosmetics::import_file(alternate_path.string());
  variants = host::cosmetics::assets();
  check(repaired.ok && repaired.already_present && variants[1].available &&
        !variants[0].selected && !variants[1].selected,
        "re-import repairs missing content while preserving Vanilla for a multi-variant slot");
  check(host::cosmetics::select_variant("PlFxGr.dat", first_id, &error),
        "a valid variant can be selected after missing-asset fallback");
  check(host::cosmetics::rename_asset(first_id, "  Green Test Variant  ", &error),
        "variant display name can be changed without changing content identity");
  host::cosmetics::configure((folder / L"port-settings.ini").string());
  variants = host::cosmetics::assets();
  check(variants[0].id == first_id && variants[0].name == "Green Test Variant" &&
        variants[0].selected,
        "renamed display name and selection persist across catalog reload");
  check(!host::cosmetics::rename_asset(first_id, "   ", &error),
        "empty display name is rejected");

  auto malformed = dat; malformed[3] ^= 1;
  fs::path bad_dat = folder / L"bad.dat"; write_file(bad_dat, malformed);
  check(!host::cosmetics::import_file(bad_dat.string()).ok, "malformed DAT is rejected");
  fs::path oversized = folder / L"oversized.dat";
  { std::ofstream file(oversized, std::ios::binary); file.seekp((std::streamoff)host::cosmetics::kMaxAssetBytes); file.put(0); }
  check(!host::cosmetics::import_file(oversized.string()).ok, "asset over size boundary is rejected before allocation");

  fs::path zip_path = folder / L"Tom Nook.zip"; write_file(zip_path, one_file_zip("Finished Tom Nook/Tom Nook.dat", dat));
  auto zip_import = host::cosmetics::import_file(zip_path.string());
  check(zip_import.ok && zip_import.already_present, "validated ZIP import reaches the same content-addressed asset");
  fs::path companion_zip = folder / L"Tom Nook with companions.zip";
  write_file(companion_zip, stored_zip({
      {"Finished Tom Nook/Tom Nook.dat", dat},
      {"Finished Tom Nook/Tom Nook CSP.png", png(136, 188)},
      {"Finished Tom Nook/TomNookStockIcon.png", png(24, 24)},
  }));
  auto companion_import = host::cosmetics::import_file(companion_zip.string());
  variants = host::cosmetics::assets();
  check(companion_import.ok && companion_import.already_present &&
        variants[0].unsupported_companions.size() == 2,
        "ordinary single-costume ZIP refresh stores CSP and stock companions");
  size_t before_vault = host::cosmetics::assets().size();
  fs::path malformed_vault = folder / L"malformed-metadata.zip";
  write_file(malformed_vault, malformed_metadata_vault(dat));
  check(!host::cosmetics::import_file(malformed_vault.string()).ok,
        "invalid Nucleus metadata field types fail closed without terminating");
  fs::path bad_vault = folder / L"bad-vault.zip"; write_file(bad_vault, vault_zip(dat, true));
  check(!host::cosmetics::import_file(bad_vault.string()).ok &&
        host::cosmetics::assets().size() == before_vault,
        "multi-asset vault validation failure leaves the previous catalog unchanged");
  fs::path vault = folder / L"vault.zip"; write_file(vault, vault_zip(dat));
  auto vault_import = host::cosmetics::import_file(vault.string());
  variants = host::cosmetics::assets();
  check(vault_import.ok && !vault_import.already_present && variants.size() == before_vault + 4,
        "saved Nucleus project preserves character, stage, and effect resources");
  size_t mapped_companions = 0;
  size_t preserved_dependencies = 0;
  std::string nucleus_id;
  for (const auto& variant : variants)
    if (variant.id.rfind("nucleus-", 0) == 0) {
      mapped_companions += variant.unsupported_companions.size();
      preserved_dependencies += variant.dependencies.size();
      if (nucleus_id.empty()) nucleus_id = variant.id;
    }
  check(mapped_companions == 4,
        "Nucleus CSP and stock companions are preserved and marked as native texture mappings");
  check(preserved_dependencies == 1, "Nucleus inter-variant dependencies are preserved");
  size_t project_visuals = 0;
  std::string stage_id, effect_id;
  for (const auto& variant : variants)
    if (variant.kind == "stage_visual" || variant.kind == "effect_visual") {
      ++project_visuals;
      if (variant.kind == "stage_visual") stage_id = variant.id;
      else effect_id = variant.id;
    }
  check(project_visuals == 2, "project-only stage and effect DATs enter the catalog");
  check(host::cosmetics::select_variant("GrNBa.dat", stage_id, &error),
        "structurally validated project stage can be selected as a full replacement");
  constexpr uint32_t stage_start = 0x00234000;
  auto stage_fst = one_file_fst(stage_start, (uint32_t)visual_dat().size(), "GrNBa.dat");
  host::cosmetics::apply_to_fst(stage_fst.data(), (uint32_t)stage_fst.size());
  // Battlefield is one of the six stage pools (cosmetic_stage_pools.cpp): a saved choice gives way to its
  // pool, which picks at each match. With the standard stage out of the pool every match serves this skin.
  g_disc_bytes.resize(std::max<size_t>(g_disc_bytes.size(), stage_start + visual_dat().size()));
  { const auto clean = visual_dat(); std::copy(clean.begin(), clean.end(), g_disc_bytes.begin() + stage_start); }
  check(host::cosmetics::set_pool_vanilla("GrNBa.dat", false, &error), "the standard Battlefield can leave its pool");
  check(host::cosmetics::plan_stage_skin(stage_fst.data(), (uint32_t)stage_fst.size(), "GrNBa.dat", 97).ok,
        "a match on Battlefield picks from its pool");
  auto full_stage = visual_dat();
  full_stage.push_back(0); be32(full_stage, 0, (uint32_t)full_stage.size());
  full_stage[0x20 + 0x60] = 2;
  check(read_be32(stage_fst.data() + 20) == full_stage.size(),
        "full project stage patches the FST for every game mode");
  std::vector<uint8_t> stage_read(full_stage.size());
  check(host::cosmetics::read(stage_start, 0, stage_read.data(), (uint32_t)stage_read.size()) ==
            host::cosmetics::OverrideRead::Success && stage_read == full_stage,
        "full project stage bytes are served by the native DVD override");
  g_disc_bytes.resize(stage_start + visual_dat().size());
  const auto clean_stage = visual_dat();
  std::copy(clean_stage.begin(), clean_stage.end(), g_disc_bytes.begin() + stage_start);
  kStrictOnlineStages = true;
  check(host::cosmetics::plan_stage_skin(stage_fst.data(), (uint32_t)stage_fst.size(), "GrNBa.dat", 98).ok,
        "the strict rule publishes the offline pick before the online read");
  host::cosmetics::freeze_for_online_session();
  std::vector<uint8_t> online_stage(full_stage.size());
  auto padded_clean_stage = clean_stage;
  padded_clean_stage.resize(full_stage.size(), 0);
  be32(padded_clean_stage, 0, (uint32_t)padded_clean_stage.size());
  check(host::cosmetics::read(stage_start, 0, online_stage.data(), (uint32_t)online_stage.size()) ==
            host::cosmetics::OverrideRead::Success && online_stage == padded_clean_stage &&
            !host::cosmetics::online_allowed(stage_start),
        "an unverified stage skin serves the original under its cached file length online");
  host::cosmetics::thaw_after_online_session();
  // Random skin choices belong to one match and never replace the saved fixed selection.
  check(!host::cosmetics::random_stage_skins(), "random stage skins default off");
  check(host::cosmetics::set_random_stage_skins(true,&error), "enable random stage skins");
  auto pick=host::cosmetics::plan_stage_skin(stage_fst.data(),(uint32_t)stage_fst.size(),"GrNBa.dat",100);
  check(pick.ok && host::cosmetics::applied_asset(stage_start)==stage_id, "offline random selects installed full stage");
  {
    // Every random pick of a stage is served at one length, so a read to the length an earlier pick
    // gave the game never runs past the end of a smaller pick.
    const uint32_t told = read_be32(stage_fst.data() + 20);
    std::vector<uint8_t> whole(told);
    check(told >= full_stage.size() &&
              host::cosmetics::read(stage_start, 0, whole.data(), told) == host::cosmetics::OverrideRead::Success &&
              read_be32(whole.data()) == told,
          "a random stage pick is served at the shared length, its length field saying the same");
  }
  check(!host::cosmetics::plan_stage_skin(stage_fst.data(),(uint32_t)stage_fst.size(),"GrNBa.dat",100).ok,
        "one match token cannot reroll a stage");
  host::cosmetics::freeze_for_online_session();
  check(!host::cosmetics::set_random_stage_skins(false,&error), "online queue freezes random setting");
  pick=host::cosmetics::plan_stage_skin(stage_fst.data(),(uint32_t)stage_fst.size(),"GrNBa.dat",101);
  check(pick.ok && host::cosmetics::applied_asset(stage_start).empty(),
        "if every enabled skin is unsafe online the pool uses the original");
  host::cosmetics::thaw_after_online_session();
  check(host::cosmetics::set_random_stage_skins(false,&error), "disable random stage skins");
  check(host::cosmetics::stage_pools()[3].vanilla_on &&
            host::cosmetics::set_pool_vanilla("GrNBa.dat", false, &error),
        "the online fallback switched Vanilla back on, and it can be switched off again offline");
  pick=host::cosmetics::plan_stage_skin(stage_fst.data(),(uint32_t)stage_fst.size(),"GrNBa.dat",102);
  check(pick.ok && host::cosmetics::applied_asset(stage_start)==stage_id,
        "with the global random switch off, Battlefield's pool still serves its only enabled skin");
  // A lockstep (Friends) session serves the game's own stage. The pool comes back after the session.
  host::cosmetics::set_lockstep_probe([] { return true; });
  pick=host::cosmetics::plan_stage_skin(stage_fst.data(),(uint32_t)stage_fst.size(),"GrNBa.dat",103);
  check(pick.ok && host::cosmetics::applied_asset(stage_start).empty(), "a lockstep session serves the standard stage over the saved one");
  host::cosmetics::set_lockstep_probe(nullptr);
  pick=host::cosmetics::plan_stage_skin(stage_fst.data(),(uint32_t)stage_fst.size(),"GrNBa.dat",104);
  check(pick.ok && host::cosmetics::applied_asset(stage_start)==stage_id, "after the lockstep session the stage pool is back");
  kStrictOnlineStages = false;
  g_disc_bytes.clear();
  g_disc_bytes = visual_dat();
  g_disc_target = "EfFxData.dat";
  check(!host::cosmetics::select_variant("EfFxData.dat", effect_id, &error),
        "project effect changing non-image data is unavailable and leaves Vanilla selected");
  {
    // An older Fox effect archive changes particle programs. It works offline and falls back online.
    const auto clean_fx = effect_dat("effFoxDataTable");
    const auto changed_fx = effect_dat("effFoxDataTable", 0xfc00, 0xc00, {0x100, 0x200, 0x300}, 7);
    std::string meta = "{\"characters\":{\"Fox\":{\"extras\":{\"shine\":[{\"id\":\"fast\",\"name\":\"Fast Shine\","
                       "\"model_file\":\"effects/fast.dat\"}]}}}}";
    fs::create_directories(folder / L"fx", ec);
    host::cosmetics::configure((folder / L"fx" / L"port-settings.ini").string());   // its own catalog
    fs::path fx_vault = folder / L"fx-vault.zip";
    write_file(fx_vault, stored_zip({{"metadata.json", std::vector<uint8_t>(meta.begin(), meta.end())},
                                     {"Fox/effects/fast.dat", changed_fx}}));
    g_disc_target = "EfFxData.dat"; g_disc_bytes = clean_fx;
    auto fx_import = host::cosmetics::import_file(fx_vault.string());
    std::string fx_id, fx_slot;
    for (const auto& variant : host::cosmetics::assets())
      if (variant.kind == "effect_visual" && variant.name == "Fast Shine") {
        fx_id = variant.id;
        fx_slot = variant.target_path + (variant.scope.empty() ? "" : "#" + variant.scope);
      }
    check(fx_import.ok && !fx_id.empty() && host::cosmetics::select_variant(fx_slot, fx_id, &error),
          "a Fox effect archive with particle changes can be selected");
    auto fx_fst = one_file_fst(0, (uint32_t)clean_fx.size(), "EfFxData.dat");
    std::vector<uint8_t> fx_read(changed_fx.size());
    // Reload what an earlier installation saved before publishing at startup.
    host::cosmetics::configure((folder / L"fx" / L"port-settings.ini").string());
    host::cosmetics::apply_to_fst(fx_fst.data(), (uint32_t)fx_fst.size());
    check(host::cosmetics::read(0, 0, fx_read.data(), (uint32_t)fx_read.size()) ==
              host::cosmetics::OverrideRead::Success && fx_read == changed_fx,
          "offline the effect archive is served");
    host::cosmetics::set_online_probe([] { return true; });
    check(!host::cosmetics::online_allowed(0) &&
              host::cosmetics::read(0, 0, fx_read.data(), (uint32_t)fx_read.size()) ==
                  host::cosmetics::OverrideRead::Success && fx_read == clean_fx,
          "online a legacy effect that changes particle programs serves the original archive");
    host::cosmetics::set_online_probe(nullptr);
    {
      // The Mods menu's install while the game runs (import_effect of the site's file): republish_effect
      // serves it from the next match, with no restart; its removal gives the disc's file back the same way.
      fs::create_directories(folder / L"fx-live", ec);
      host::cosmetics::configure((folder / L"fx-live" / L"port-settings.ini").string());
      auto live_fst = one_file_fst(0, (uint32_t)clean_fx.size(), "EfFxData.dat");
      const auto retail_fst = live_fst;
      for (const bool particles : {false, true}) {
        host::release_scope::set_setting(host::release_scope::kParticles, particles);
        host::cosmetics::apply_to_fst(live_fst.data(), (uint32_t)live_fst.size());
        host::cosmetics::freeze_for_online_session();
        check(live_fst == retail_fst && host::cosmetics::session_profile().active_assets == 0 &&
                  host::cosmetics::online_allowed(0) &&
                  host::cosmetics::read(0, 0, fx_read.data(), (uint32_t)fx_read.size()) ==
                      host::cosmetics::OverrideRead::NotOverridden,
              "with an empty catalog, either Particles setting leaves the startup FST and online effect read retail");
        host::cosmetics::thaw_after_online_session();
      }
      const fs::path loose = folder / L"fx-live-EfFxData.dat";
      write_file(loose, changed_fx);
      const auto live = host::cosmetics::import_effect(loose.string());
      auto again = host::cosmetics::republish_effect(live_fst.data(), (uint32_t)live_fst.size(), "EfFxData.dat");
      check(live.ok && again.ok && again.files.size() == 1 && again.files[0].overridden &&
                again.files[0].asset_id == live.asset_id && !again.files[0].content.empty(),
            "an effect installed while the game runs is published again at once");
      std::vector<uint8_t> live_read(changed_fx.size());
      check(host::cosmetics::read(0, 0, live_read.data(), (uint32_t)live_read.size()) ==
                host::cosmetics::OverrideRead::Success && live_read == changed_fx,
            "the next read of the effect file is the installed effect");
      check(!host::cosmetics::republish_effect(live_fst.data(), (uint32_t)live_fst.size(), "PlFxNr.dat").ok &&
                !host::cosmetics::republish_effect(live_fst.data(), (uint32_t)live_fst.size(), "GrNBa.dat").ok,
            "republish_effect takes effect files only");
      std::string freed;
      check(host::cosmetics::remove_asset(live.asset_id, &error, &freed) && freed == "EfFxData.dat",
            "removing the selected effect names its file");
      again = host::cosmetics::republish_effect(live_fst.data(), (uint32_t)live_fst.size(), freed);
      check(again.ok && again.files.size() == 1 && !again.files[0].overridden &&
                host::cosmetics::applied_asset(0).empty() &&
                host::cosmetics::read(0, 0, live_read.data(), (uint32_t)live_read.size()) ==
                    host::cosmetics::OverrideRead::NotOverridden,
            "after the removal the disc's effect file is served again");
    }
    {
      // An effect file served slot by slot (cosmetic_effect_slots.cpp): one of every slot, then a Falcon
      // Punch one, both laid out as the disc's file, combine; each slot names its source; removing the
      // punch hands it back; one slot can be the disc's own; an effect installed unchosen takes nothing.
      fs::create_directories(folder / L"fx-slots", ec);
      host::cosmetics::configure((folder / L"fx-slots" / L"port-settings.ini").string());
      const auto clean_ca = effect_slots_fixture::make(0, nullptr, true);
      const uint32_t punch_at = clean_ca.gen4001, kick_at = clean_ca.kick;
      auto all_bytes = clean_ca.bytes, punch_bytes = clean_ca.bytes;
      all_bytes[punch_at] ^= 0x11; all_bytes[kick_at] ^= 0x01;
      punch_bytes[punch_at] ^= 0x55;
      g_disc_target = "EfCaData.dat"; g_disc_bytes = clean_ca.bytes;
      const fs::path all_file = folder / L"American Falcon.dat", punch_file = folder / L"Honduran Punch.dat";
      write_file(all_file, all_bytes);
      write_file(punch_file, punch_bytes);
      const auto all_fx = host::cosmetics::import_effect(all_file.string());
      const auto punch_fx = host::cosmetics::import_effect(punch_file.string());
      auto ca_fst = one_file_fst(0, (uint32_t)clean_ca.bytes.size(), "EfCaData.dat");
      host::cosmetics::apply_to_fst(ca_fst.data(), (uint32_t)ca_fst.size());
      std::vector<uint8_t> served(clean_ca.bytes.size());
      const auto read_served = [&] {
        return host::cosmetics::read(0, 0, served.data(), (uint32_t)served.size()) == host::cosmetics::OverrideRead::Success;
      };
      check(all_fx.ok && punch_fx.ok && read_served() && served[punch_at] == punch_bytes[punch_at] &&
                served[kick_at] == all_bytes[kick_at],
            "the punch of the punch effect and the kick of the other are served together");
      host::cosmetics::EffectSlots slots;
      const auto source_of = [&](const char* name) {
        for (const auto& s : slots.slots) if (s.name == name) return s.source_id;
        return std::string("?");
      };
      check(host::cosmetics::effect_slots_of("EfCaData.dat", &slots, &error) && source_of("Falcon Punch") == punch_fx.asset_id &&
                source_of("Falcon Kick") == all_fx.asset_id && slots.whole_id.empty() && slots.effects.size() == 2,
            "each slot names its source");
      std::vector<std::string> changes;
      std::vector<host::cosmetics::EffectTaken> taken;
      bool whole = true;
      check(host::cosmetics::effect_takes(all_fx.asset_id, &changes, &whole, &taken, &error) && !whole &&
                taken.size() == 1 && taken[0].asset_id == punch_fx.asset_id && taken[0].slots == std::vector<std::string>{"Falcon Punch"},
            "using the other again would take the Falcon Punch from the punch effect");
      std::string freed;
      check(host::cosmetics::remove_asset(punch_fx.asset_id, &error, &freed) && freed == "EfCaData.dat",
            "removing the punch effect names its file");
      host::cosmetics::republish_effect(ca_fst.data(), (uint32_t)ca_fst.size(), freed);
      check(read_served() && served == all_bytes && host::cosmetics::effect_slots_of("EfCaData.dat", &slots, &error) &&
                source_of("Falcon Punch") == all_fx.asset_id,
            "the punch goes back to the effect that changes every slot");
      check(host::cosmetics::set_effect_slot("EfCaData.dat", "Falcon Kick", "", &error), "a slot set to the disc's own");
      host::cosmetics::republish_effect(ca_fst.data(), (uint32_t)ca_fst.size(), "EfCaData.dat");
      check(read_served() && served[kick_at] == clean_ca.bytes[kick_at] && served[punch_at] == all_bytes[punch_at],
            "that slot is served as the disc has it, the others as before");
      const auto unchosen = host::cosmetics::import_effect(punch_file.string(), false);
      check(unchosen.ok && host::cosmetics::effect_slots_of("EfCaData.dat", &slots, &error) &&
                source_of("Falcon Punch") == all_fx.asset_id,
            "an effect installed unchosen takes no slot");
      check(host::cosmetics::use_effect(unchosen.asset_id, &error) && host::cosmetics::effect_slots_of("EfCaData.dat", &slots, &error) &&
                source_of("Falcon Punch") == unchosen.asset_id,
            "used, it takes the slots it changes");
      host::cosmetics::configure((folder / L"fx-slots" / L"port-settings.ini").string());
      check(host::cosmetics::effect_slots_of("EfCaData.dat", &slots, &error) && source_of("Falcon Punch") == unchosen.asset_id &&
                source_of("Falcon Kick").empty(),
            "the slots' sources are saved");
      g_disc_target.clear(); g_disc_bytes.clear();
    }
    host::cosmetics::configure((folder / L"port-settings.ini").string());   // back to the main catalog
  }
  g_disc_target.clear(); g_disc_bytes.clear();
  auto repeated_vault = host::cosmetics::import_file(vault.string());
  check(repeated_vault.ok && repeated_vault.already_present &&
        host::cosmetics::assets().size() == before_vault + 4,
        "repeated Nucleus vault import is idempotent by stable metadata identity");
  check(host::cosmetics::select_variant("PlFxGr.dat", nucleus_id, &error),
        "Nucleus variant with companions can be selected");
  fs::path unsafe_zip = folder / L"unsafe.zip"; write_file(unsafe_zip, one_file_zip("../escape.dat", dat));
  std::vector<std::string> names; std::string zip_error;
  check(!host::cosmetics::testing::inspect_zip(unsafe_zip.string(), &names, &zip_error),
        "ZIP traversal path is rejected");

  constexpr uint32_t start = 0x00123400;
  // The disc slot is shorter than the costume: a costume that is not proven skeleton-equal (this
  // test disc has no clean copy) is padded to the disc's extent for the online fallback, and a
  // shorter slot keeps the override's own length.
  auto fst = one_file_fst(start, 0x20);
  host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
  check(read_be32(fst.data() + 20) == dat.size(), "FST logical file size is patched");
  auto session = host::cosmetics::session_profile();
  check(session.active_assets == 1 && host::cosmetics::runtime_initialized(), "runtime snapshot has one active asset");
  auto active_companions = host::cosmetics::active_companions();
  check(active_companions.size() == 2 && active_companions[0].target_path == "PlFxGr.dat" &&
        active_companions[1].target_path == "PlFxGr.dat",
        "selected Nucleus CSP and stock PNGs enter the immutable runtime snapshot");
  uint8_t partial[16]{};
  check(host::cosmetics::read(start, 4, partial, sizeof partial) == host::cosmetics::OverrideRead::Success &&
        std::memcmp(partial, dat.data() + 4, sizeof partial) == 0, "partial file-relative override read");
  uint8_t tail[32]; std::memset(tail, 0xcc, sizeof tail);
  check(host::cosmetics::read(start, (uint32_t)dat.size() - 10, tail, sizeof tail) == host::cosmetics::OverrideRead::Success,
        "aligned final read succeeds");
  check(std::memcmp(tail, dat.data() + dat.size() - 10, 10) == 0, "aligned final read preserves payload");
  bool zero_tail = true; for (size_t i = 10; i < sizeof tail; ++i) zero_tail &= tail[i] == 0;
  check(zero_tail, "aligned final read zero-fills bounded padding");
  uint8_t too_far[64]{};
  check(host::cosmetics::read(start, (uint32_t)dat.size() - 10, too_far, sizeof too_far) == host::cosmetics::OverrideRead::Failed,
        "unbounded read past override fails closed");
  check(host::cosmetics::read(start + 1, 0, partial, sizeof partial) == host::cosmetics::OverrideRead::NotOverridden,
        "unrelated disc file falls back to vanilla");

  host::cosmetics::freeze_for_online_session();
  check(host::cosmetics::session_profile().frozen, "online integration hook exposes frozen session");
  host::cosmetics::thaw_after_online_session();
  check(!host::cosmetics::session_profile().frozen, "online integration hook thaws session");

  check(host::cosmetics::restore_vanilla(&error) && host::cosmetics::pending_restart(),
        "Restore Vanilla persists a staged profile change");
  auto vanilla_fst = one_file_fst(start, 0x10000);
  host::cosmetics::apply_to_fst(vanilla_fst.data(), (uint32_t)vanilla_fst.size());
  check(read_be32(vanilla_fst.data() + 20) == 0x10000 &&
        host::cosmetics::session_profile().active_assets == 0,
        "Restore Vanilla leaves FST untouched and clears runtime overrides after restart boundary");
  check(host::cosmetics::read(start, 0, partial, sizeof partial) == host::cosmetics::OverrideRead::NotOverridden,
        "Restore Vanilla clears affected read cache/snapshot");
  check(host::cosmetics::active_companions().empty(),
        "Restore Vanilla clears companion texture mappings at the restart boundary");

  fs::path bracket_folder = folder / L"bracket-stage";
  fs::create_directories(bracket_folder, ec);
  host::cosmetics::configure((bracket_folder / L"port-settings.ini").string());
  auto bracket_stage = one_file_zip("Shiny PokeFloats PkFlt_2][GrPu.dat", visual_dat());
  const std::string bracket_metadata =
      "{\"characters\":{},\"stages\":{\"poke_floats\":{\"variants\":[{"
      "\"id\":\"blue-sky\",\"name\":\"Blue Sky Poke Floats\","
      "\"filename\":\"blue-sky.zip\"}]}}}";
  auto bracket_vault = stored_zip({
      {"metadata.json", std::vector<uint8_t>(bracket_metadata.begin(), bracket_metadata.end())},
      {"das/poke_floats/blue-sky.zip", bracket_stage},
  });
  fs::path bracket_path = folder / L"bracket-stage.zip";
  write_file(bracket_path, bracket_vault);
  auto bracket_import = host::cosmetics::import_file(bracket_path.string());
  auto bracket_assets = host::cosmetics::assets();
  check(bracket_import.ok && bracket_assets.size() == 1 &&
            bracket_assets[0].kind == "stage_visual" &&
            bracket_assets[0].target_path == "GrPu.dat",
        "project Poke Floats stage accepts a literal square-bracket DAT filename");

  fs::path nucleus_download = folder / L"files.zip";
  write_file(nucleus_download, one_file_zip("GrNBa_precursor_default.dat", visual_dat()));
  auto nucleus_import = host::cosmetics::import_file(nucleus_download.string());
  auto nucleus_assets = host::cosmetics::assets();
  // (Battlefield's skins join its pool: no saved choice.)
  check(nucleus_import.ok && std::any_of(nucleus_assets.begin(), nucleus_assets.end(),
        [](const auto& asset) { return asset.target_path == "GrNBa.dat" && !asset.selected &&
                                     asset.name == "GrNBa_precursor_default"; }),
        "generic Nucleus download identifies its Battlefield variant by the DAT name, in Battlefield's pool");

  auto named_stage = visual_dat(); named_stage[0x20 + 0x60] = 3;
  fs::path named_stage_path = folder / L"Any Custom Name.dat";
  write_file(named_stage_path, named_stage);
  check(!host::cosmetics::import_file(named_stage_path.string()).ok,
        "automatic import does not guess a stage from an arbitrary filename");
  check(host::cosmetics::import_stage_dat(named_stage_path.string(), "GrNBa.dat").ok,
        "a named raw DAT imports when the replacement stage is explicitly chosen");
  const auto manual_assets = host::cosmetics::assets();
  check(std::any_of(manual_assets.begin(), manual_assets.end(), [](const auto& asset) {
          return asset.name == "Any Custom Name" && asset.target_path == "GrNBa.dat" && !asset.selected;
        }), "a manually placed stage DAT goes to the chosen target (Battlefield: its pool)");
  check(!host::cosmetics::import_stage_dat(named_stage_path.string(), "NotAStage.dat").ok,
        "manual stage import rejects an unknown target");
  auto disguised = visual_dat();
  static constexpr char stage_symbol[] = "map_head";
  const auto name_at = std::search(disguised.begin(), disguised.end(), stage_symbol, stage_symbol + 8);
  if (name_at != disguised.end()) *name_at = 'x';
  write_file(folder / "not a stage.dat", disguised);
  check(!host::cosmetics::import_stage_dat((folder / "not a stage.dat").string(), "GrNBa.dat").ok,
        "manual target selection cannot turn a non-stage DAT into a stage");
  check(host::cosmetics::stage_slots().size() == 33,
        "all 29 standard arenas and four Stadium transformations are offered");
  fs::path corneria_path = folder / L"GrCn_custom.dat";
  write_file(corneria_path, visual_dat());
  check(host::cosmetics::import_file(corneria_path.string()).ok,
        "raw stage recognition covers standard arenas beyond the tournament stages");

  fs::path stadium_path = folder / L"GrPs1.dat";
  write_file(stadium_path, visual_dat());
  auto stadium_import = host::cosmetics::import_file(stadium_path.string());
  bracket_assets = host::cosmetics::assets();
  check(stadium_import.ok && std::any_of(bracket_assets.begin(), bracket_assets.end(),
        [](const auto& asset) { return asset.target_path == "GrPs1.dat" && asset.selected; }),
        "standalone Stadium transformation imports to its own disc resource");
  constexpr uint32_t stadium_start = 0x00278000;
  auto stadium_base_fst = one_file_fst(stadium_start, (uint32_t)visual_dat().size(), "GrPs.dat");
  host::cosmetics::apply_to_fst(stadium_base_fst.data(), (uint32_t)stadium_base_fst.size());
  uint8_t stadium_probe[16]{};
  check(host::cosmetics::read(stadium_start, 0, stadium_probe, sizeof stadium_probe) ==
            host::cosmetics::OverrideRead::NotOverridden,
        "Stadium transformation cannot override base GrPs.dat");
  auto stadium_variant_fst = one_file_fst(stadium_start, (uint32_t)visual_dat().size(), "GrPs1.dat");
  host::cosmetics::apply_to_fst(stadium_variant_fst.data(), (uint32_t)stadium_variant_fst.size());
  check(host::cosmetics::read(stadium_start, 0, stadium_probe, sizeof stadium_probe) ==
            host::cosmetics::OverrideRead::Success,
        "Stadium transformation overrides only GrPs1.dat");

  // The six legal stages' pools (cosmetic_stage_pools.cpp): a stage's installed skins and the standard stage,
  // one of them picked at random for each match from the host's own random numbers.
  {
    fs::path pool_folder = folder / L"stage-pools";
    fs::create_directories(pool_folder, ec);
    host::cosmetics::configure((pool_folder / L"port-settings.ini").string());
    constexpr uint32_t bf_at = 0x00300000;
    const auto bf = visual_dat();
    g_disc_bytes.assign(bf_at + bf.size(), 0);
    std::copy(bf.begin(), bf.end(), g_disc_bytes.begin() + bf_at);
    auto pool_fst = one_file_fst(bf_at, (uint32_t)bf.size(), "GrNBa.dat");
    for (int i = 0; i < 3; ++i) {
      auto skin = visual_dat(); skin[0x20 + 0x60] = (uint8_t)(5 + i);
      const fs::path skin_path = pool_folder / (L"Pool " + std::to_wstring(i) + L" GrNBa.dat");
      write_file(skin_path, skin);
      check(host::cosmetics::import_file(skin_path.string()).ok, "a Battlefield skin imports into its pool");
    }
    std::vector<std::string> ids;
    bool any_selected = false;
    for (const auto& asset : host::cosmetics::assets())
      if (asset.target_path == "GrNBa.dat") { ids.push_back(asset.id); any_selected |= asset.selected; }
    const auto pools = host::cosmetics::stage_pools();
    const auto bf_pool = std::find_if(pools.begin(), pools.end(), [](const auto& p) { return p.target_path == "GrNBa.dat"; });
    check(pools.size() == 6 && bf_pool != pools.end() && bf_pool->skins.size() == 3 && bf_pool->vanilla_on && !any_selected,
          "the six stages each have a pool; Battlefield's holds its three skins and the standard stage, with no saved choice");
    check(!host::cosmetics::set_pool_vanilla("GrSt.dat", false, &error),
          "Vanilla stays on when no other look is installed");
    host::cosmetics::apply_to_fst(pool_fst.data(), (uint32_t)pool_fst.size());
    check(host::cosmetics::set_pool_vanilla("GrNBa.dat", false, &error) && !host::cosmetics::stage_pools()[3].vanilla_on,
          "the standard Battlefield can leave its pool");
    std::map<std::string, int> seen;
    bool standard = false, all_ok = true;
    for (uint64_t token = 200; token < 260; ++token) {
      all_ok &= host::cosmetics::plan_stage_skin(pool_fst.data(), (uint32_t)pool_fst.size(), "GrNBa.dat", token).ok;
      const std::string applied = host::cosmetics::applied_asset(bf_at);
      if (applied.empty()) standard = true; else ++seen[applied];
    }
    check(all_ok && !standard && seen.size() == 3,
          "with the standard stage out, every match picks one of the three skins, and each of them comes up");
    check(host::cosmetics::set_stage_skin_enabled(ids[0], false, &error) &&
              host::cosmetics::set_stage_skin_enabled(ids[1], false, &error) &&
              !host::cosmetics::set_stage_skin_enabled(ids[2], false, &error),
          "skins can be excluded but the only enabled look cannot be switched off");
    host::cosmetics::configure((pool_folder / L"port-settings.ini").string());
    const auto restarted = host::cosmetics::stage_pools()[3];
    check(!restarted.vanilla_on && restarted.skins.size() == 3 &&
              !restarted.skins[0].enabled && !restarted.skins[1].enabled && restarted.skins[2].enabled,
          "switches survive a restart and off skins remain installed");
    pool_fst = one_file_fst(bf_at, (uint32_t)bf.size(), "GrNBa.dat");   // the disc's own table again, as at a start
    host::cosmetics::apply_to_fst(pool_fst.data(), (uint32_t)pool_fst.size());
    check(host::cosmetics::plan_stage_skin(pool_fst.data(), (uint32_t)pool_fst.size(), "GrNBa.dat", 300).ok &&
              host::cosmetics::applied_asset(bf_at) == ids[2],
          "the only enabled skin is served for the match after restart");
    host::cosmetics::set_online_probe([] { return true; });
    check(host::cosmetics::plan_stage_skin(pool_fst.data(), (uint32_t)pool_fst.size(), "GrNBa.dat", 301).ok &&
              host::cosmetics::applied_asset(bf_at) == ids[2] &&
              !host::cosmetics::stage_pools()[3].vanilla_on && host::cosmetics::stage_pool_refusal(ids[2]).empty(),
          "the default online rule keeps the enabled look usable in the match and Manage");
    // Under the strict rule a valid offline look without an online form leaves Vanilla as the only playable one.
    kStrictOnlineStages = true;
    check(host::cosmetics::plan_stage_skin(pool_fst.data(), (uint32_t)pool_fst.size(), "GrNBa.dat", 302).ok &&
              host::cosmetics::applied_asset(bf_at).empty(),
          "the last enabled look failing its online check serves Vanilla");
    const auto fallback = host::cosmetics::stage_pools()[3];
    check(fallback.vanilla_on && !fallback.skins[2].enabled && !fallback.skins[2].refusal.empty() &&
              !host::cosmetics::set_pool_vanilla("GrNBa.dat", false, &error),
          "Manage and the last-look guard agree with the match on a rejected skin");
    host::cosmetics::set_online_probe(nullptr);
    const auto settings = (pool_folder / L"port-settings.ini").string();
    host::cosmetics::configure(settings);
    check(host::cosmetics::stage_pools()[3].vanilla_on,
          "the fallback is saved and Vanilla stays on when the rejected look becomes usable");
    kStrictOnlineStages = false;

    check(host::cosmetics::set_pool_vanilla("GrNBa.dat", false, &error), "Vanilla can be switched off again");
    const auto state_path = pool_folder / L"CosmeticMods" / L"state.json";
    const auto saved_bytes = read_file(state_path);
    std::string hand_edited(saved_bytes.begin(), saved_bytes.end());
    const auto vanilla_off = hand_edited.find("\"stage_pool_vanilla_off\"");
    const auto filename = hand_edited.find("\"GrNBa.dat\"", vanilla_off);
    check(filename != std::string::npos, "the Vanilla exclusion is saved to the profile");
    if (filename != std::string::npos) hand_edited.replace(filename, 11, "\"grnba.dat\", \"not-a-stage.dat\"");
    write_file(state_path, std::vector<uint8_t>(hand_edited.begin(), hand_edited.end()));
    host::cosmetics::configure(settings);
    check(!host::cosmetics::stage_pools()[3].vanilla_on &&
              host::cosmetics::plan_stage_skin(pool_fst.data(), (uint32_t)pool_fst.size(), "GrNBa.dat", 303).ok &&
              host::cosmetics::applied_asset(bf_at) == ids[2],
          "a hand-edited lowercase stage filename names the same pool in Manage and the match");
    for (const auto& id : ids) host::cosmetics::remove_asset(id, &error);
    check(host::cosmetics::plan_stage_skin(pool_fst.data(), (uint32_t)pool_fst.size(), "GrNBa.dat", 304).ok &&
              host::cosmetics::applied_asset(bf_at).empty() && host::cosmetics::stage_pools()[3].vanilla_on,
          "uninstalling the last enabled look with Vanilla off restores Vanilla in the match and Manage");
    const auto rewrite = read_file(state_path);
    const std::string rewritten(rewrite.begin(), rewrite.end());
    check(rewritten.find("stage_pool_vanilla_off") == std::string::npos && rewritten.find("not-a-stage.dat") == std::string::npos,
          "an unknown stage name and an empty pool exclusion are dropped from the save");
    // Pokemon Stadium: a skin with all four transformations, or none.
    const fs::path ps_path = pool_folder / L"Pool GrPs.dat";
    write_file(ps_path, visual_dat());
    check(host::cosmetics::import_file(ps_path.string()).ok, "a Stadium skin imports into its pool");
    std::string ps_id;
    for (const auto& asset : host::cosmetics::assets()) if (asset.target_path == "GrPs.dat") ps_id = asset.id;
    check(!host::cosmetics::import_stage_card(ps_path.string(), "", "GrPs.dat", {ps_id, ps_id, ps_id}).result.ok,
          "a Stadium skin with only some of its transformations is refused as a set");
    g_disc_bytes.clear();
  }

  {
    const auto stadium = folder / L"stadium-bundles";
    fs::create_directories(stadium, ec);
    host::cosmetics::configure((stadium / L"settings.ini").string());
    const std::array<std::string, 5> files{"GrPs.dat", "GrPs1.dat", "GrPs2.dat", "GrPs3.dat", "GrPs4.dat"};
    const auto original = visual_dat();
    const auto original_size = (uint32_t)original.size();
    const uint32_t stride = 0x1000;
    std::vector<uint8_t> fst(12 * (files.size() + 1), 0);
    be32(fst, 0, 0x01000000); be32(fst, 8, (uint32_t)files.size() + 1);
    g_disc_bytes.assign(stride * files.size(), 0);
    const uint32_t names = (uint32_t)fst.size();
    std::vector<std::pair<std::string, std::vector<uint8_t>>> pack;
    for (size_t i = 0; i < files.size(); ++i) {
      be32(fst, 12 * (i + 1), (uint32_t)fst.size() - names);
      be32(fst, 12 * (i + 1) + 4, (uint32_t)i * stride);
      be32(fst, 12 * (i + 1) + 8, original_size);
      fst.insert(fst.end(), files[i].begin(), files[i].end());
      fst.push_back(0);
      std::copy(original.begin(), original.end(), g_disc_bytes.begin() + i * stride);
      auto skin = original;
      skin[0x220] = (uint8_t)(i + 1);
      pack.emplace_back(files[i], std::move(skin));
    }
    auto long_form = pack[1].second;
    long_form.resize(0x60000, 0);
    be32(long_form, 0, (uint32_t)long_form.size());
    pack[1].second = long_form;
    const auto original_fst = fst;
    const auto import_card = [&](const char* name) {
      const auto path = stadium / name;
      write_file(path, stored_zip(pack));
      return host::cosmetics::import_stage_card(path.string(), "", "GrPs.dat").result;
    };
    const auto first = import_card("First.zip");
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    const auto initial_pool = host::cosmetics::stage_pools()[2];
    check(first.ok && !first.asset_id.empty() && initial_pool.skins.size() == 1 &&
              initial_pool.skins[0].enabled && initial_pool.skins[0].forms.size() == 4,
          "one Stadium card records its full set as one usable look");
    check(host::cosmetics::set_pool_vanilla("GrPs.dat", false, &error) &&
              host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 400).ok &&
              host::cosmetics::applied_asset(0) == first.asset_id &&
              !host::cosmetics::applied_asset(stride).empty() && read_be32(fst.data() + 32) == long_form.size(),
          "the single card serves its enlarged transformation with its base");
    for (size_t i = 2; i < files.size(); ++i) pack[i].second[0x220] = 12;
    const auto second = import_card("Second.zip");
    check(second.ok && second.asset_id != first.asset_id,
          "an identical Stadium base with different forms imports as a distinct look");
    const auto settings = (stadium / L"settings.ini").string();
    host::cosmetics::configure(settings);
    fst = original_fst;
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    const auto both = host::cosmetics::stage_pools()[2];
    check(both.skins.size() == 2 && both.skins[0].forms.size() == 4 && both.skins[1].forms.size() == 4 &&
              both.skins[0].forms[0] == both.skins[1].forms[0] && both.skins[0].forms[1] != both.skins[1].forms[1],
          "both looks retain their own transformations after restarting");
    if (both.skins.size() == 2 && both.skins[0].forms.size() == 4 && both.skins[1].forms.size() == 4) {
      const auto first_member = std::find_if(both.skins.begin(), both.skins.end(),
                                           [&](const auto& member) { return member.asset_id == first.asset_id; });
      check(first_member != both.skins.end() && host::cosmetics::set_stage_skin_enabled(second.asset_id, false, &error) &&
                host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 404).ok &&
                host::cosmetics::applied_asset(2 * stride) == first_member->forms[1] &&
                host::cosmetics::set_stage_skin_enabled(second.asset_id, true, &error),
            "turning one look off still serves the other look's own transformation");
    }
    check(host::cosmetics::remove_asset(first.asset_id, &error), "one of the identical bases can be removed");
    const auto surviving_pool = host::cosmetics::stage_pools()[2];
    check(host::cosmetics::assets().size() == 5 && surviving_pool.skins.size() == 1 &&
              surviving_pool.skins[0].enabled && surviving_pool.skins[0].forms.size() == 4 &&
              initial_pool.skins.size() == 1 && initial_pool.skins[0].forms.size() == 4 &&
              surviving_pool.skins[0].forms.front() == initial_pool.skins[0].forms.front() &&
              surviving_pool.skins[0].forms.back() != initial_pool.skins[0].forms.back(),
          "the shared form survives along with the second look's own transformations");
    check(host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 401).ok &&
              host::cosmetics::applied_asset(0) == second.asset_id &&
              initial_pool.skins.size() == 1 && initial_pool.skins[0].forms.size() == 4 &&
              host::cosmetics::applied_asset(stride) == initial_pool.skins[0].forms[0],
          "the surviving card still serves its shared transformation");
    pack[0].second[0x220] = 24;
    pack[1].second.resize(MU_STADIUM_FORM_CAPACITY + 1, 0);
    be32(pack[1].second, 0, (uint32_t)pack[1].second.size());
    const auto too_large = import_card("Oversized.zip");
    const auto pool = host::cosmetics::stage_pools()[2];
    const auto rejected = std::find_if(pool.skins.begin(), pool.skins.end(), [&](const auto& member) {
      return member.asset_id == too_large.asset_id;
    });
    check(too_large.ok && rejected != pool.skins.end() && !rejected->enabled &&
              rejected->refusal.find("transformation buffer") != std::string::npos,
          "an oversized transformation makes the whole look unusable with its reason");
    check(host::cosmetics::remove_asset(second.asset_id, &error) &&
              host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 402).ok &&
              host::cosmetics::applied_asset(0).empty() && host::cosmetics::applied_asset(stride).empty() &&
              read_be32(fst.data() + 32) <= MU_STADIUM_FORM_CAPACITY,
          "a refused transformation cannot be served or enlarge the original past the buffer");
    const auto independent_path = stadium / "Independent GrPs1.dat";
    write_file(independent_path, long_form);
    const auto independent = host::cosmetics::import_stage_card(independent_path.string(), "", "GrPs1.dat").result;
    const auto independent_enabled = [&] {
      const auto pools = host::cosmetics::stage_pools();
      const auto forms = std::find_if(pools.begin(), pools.end(), [](const auto& p) { return p.target_path == "GrPs1.dat"; });
      return forms != pools.end() && std::any_of(forms->skins.begin(), forms->skins.end(), [&](const auto& member) {
        return member.asset_id == independent.asset_id && member.enabled && member.refusal.empty();
      });
    };
    check(independent.ok && independent_enabled() &&
              host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 403).ok &&
              host::cosmetics::applied_asset(0).empty() &&
              host::cosmetics::applied_asset(stride) == independent.asset_id,
          "an unusable base look leaves a usable standalone transformation available and served");
    check(host::cosmetics::remove_asset(too_large.asset_id, &error), "the oversized look can be removed");

    // Five separate cards pass the installed form IDs to the base import. They give the same ID
    // as a complete archive and keep an earlier standalone choice while the full look is installed.
    const auto base_path = stadium / "Five cards GrPs.dat";
    pack[0].second[0x220] = 24;
    write_file(base_path, pack[0].second);
    const auto forms_for_cards = [&] {
      std::vector<std::string> ids;
      for (size_t i = 1; i < files.size(); ++i) {
        const auto path = stadium / files[i];
        write_file(path, pack[i].second);
        const auto part = host::cosmetics::import_stage_card(path.string(), "", files[i], {}, true).result;
        check(part.ok && !part.asset_id.empty(), "a separate Stadium card imports its form");
        ids.push_back(part.asset_id);
      }
      return ids;
    };
    pack[1].second = original;
    auto first_forms = forms_for_cards();
    const auto five_first = host::cosmetics::import_stage_card(base_path.string(), "", "GrPs.dat", first_forms).result;
    const auto same_archive = import_card("Same five.zip");
    pack[2].second[0x220] += 1;
    auto second_forms = forms_for_cards();
    const auto five_second = host::cosmetics::import_stage_card(base_path.string(), "", "GrPs.dat", second_forms).result;
    check(five_first.ok && same_archive.ok && same_archive.already_present && five_first.asset_id == same_archive.asset_id &&
              five_second.ok && five_second.asset_id != five_first.asset_id,
          "five-card imports distinguish forms and share identity with equivalent archives");
    check(!host::cosmetics::stage_pool_refusal(independent.asset_id).empty() &&
              host::cosmetics::set_pool_vanilla("GrPs.dat", false, &error) &&
              host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 406).ok &&
              host::cosmetics::applied_asset(stride) == first_forms[0],
          "a usable base claims its transformations as before");
    const auto stored_base = stadium / "CosmeticMods" / "assets" / five_first.asset_id / "GrPs.dat";
    check(fs::remove(stored_base) && fs::remove(stadium / "CosmeticMods" / "assets" / five_second.asset_id / "GrPs.dat"),
          "the installed bases are missing from disk");
    check(independent_enabled() &&
              host::cosmetics::plan_stage_skin(fst.data(), (uint32_t)fst.size(), "GrPs.dat", 405).ok &&
              host::cosmetics::applied_asset(stride) == independent.asset_id,
          "missing base files leave an existing standalone choice available even before app restart");
    host::cosmetics::configure(settings);
    fst = original_fst;
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    check(independent_enabled() && host::cosmetics::applied_asset(stride) == independent.asset_id,
          "missing Stadium bases also leave the independent look in place after restart");
    g_disc_bytes.clear();
  }

  // A costume file named .usd, and the English twin of its slot. The disc holds PlCaRe.dat and
  // PlCaRe.usd for Captain Falcon's red costume, and the English game loads the .usd.
  using host::cosmetics::OverrideRead;
  fs::path usd_folder = folder / L"usd";
  fs::create_directories(usd_folder, ec);
  host::cosmetics::configure((usd_folder / L"port-settings.ini").string());
  const auto falcon_red = rooted_dat({"PlyCaptain5KRe_Share_joint"});
  fs::path falcon_path = usd_folder / L"PlCaRe.usd";
  write_file(falcon_path, falcon_red);
  auto falcon_import = host::cosmetics::import_file(falcon_path.string());
  auto usd_assets = host::cosmetics::assets();
  check(falcon_import.ok && usd_assets.size() == 1 && usd_assets[0].target_path == "PlCaRe.dat",
        "a costume file named .usd imports to its slot");
  check(host::cosmetics::select_variant("PlCaRe.dat", falcon_import.asset_id, &error),
        "the imported .usd costume can be selected");
  auto usd_zip_path = usd_folder / L"falcon.zip";
  write_file(usd_zip_path, one_file_zip("Blood Falcon/PlCaRe.usd", falcon_red));
  auto usd_zip_import = host::cosmetics::import_file(usd_zip_path.string());
  check(usd_zip_import.ok && usd_zip_import.already_present,
        "a ZIP whose costume member is named .usd is read like a .dat member");
  constexpr uint32_t twin_dat_start = 0x00200000, twin_usd_start = 0x00300000, twin_usd_size = 0x100;
  auto twin_fst = two_file_fst("PlCaRe.dat", twin_dat_start, 0x40, "PlCaRe.usd", twin_usd_start, twin_usd_size);
  host::cosmetics::apply_to_fst(twin_fst.data(), (uint32_t)twin_fst.size());
  check(read_be32(twin_fst.data() + 20) == falcon_red.size() && read_be32(twin_fst.data() + 32) == twin_usd_size,
        "PlCaRe.dat and its English twin PlCaRe.usd are both replaced");
  check(host::cosmetics::session_profile().active_assets == 1,
        "one costume counts once although two disc files serve it");
  std::vector<uint8_t> served_dat(falcon_red.size()), served_usd(twin_usd_size);
  check(host::cosmetics::read(twin_dat_start, 0, served_dat.data(), (uint32_t)served_dat.size()) == OverrideRead::Success &&
            served_dat == falcon_red,
        "the .dat slot serves the costume");
  check(host::cosmetics::read(twin_usd_start, 0, served_usd.data(), twin_usd_size) == OverrideRead::Success &&
            read_be32(served_usd.data()) == twin_usd_size &&
            std::equal(falcon_red.begin() + 4, falcon_red.end(), served_usd.begin() + 4) &&
            std::all_of(served_usd.begin() + falcon_red.size(), served_usd.end(), [](uint8_t b) { return b == 0; }),
        "the English twin serves the costume, padded to its disc file's length");

  // One file length, offline and online. The game checks that an archive's own length field
  // equals the file's length and stops when they differ. A costume whose skeleton cannot be made the
  // disc's (its tree has another shape) is used offline only, and online the disc's own file is
  // served: both must carry the length the game was given for the file. The costumes keep the disc's
  // joint count (the game's parts table is built for it; another count is refused), and hang one
  // bone elsewhere in the tree.
  fs::path length_folder = folder / L"length";
  fs::create_directories(length_folder, ec);
  host::cosmetics::configure((length_folder / L"port-settings.ini").string());
  const auto three_joints = skeleton_dat(0x2, 5.0f, false);
  const auto longer_moved = skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, true, false, 0x40);
  const auto longer_disc = skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, false, false, 0x40);
  const auto moved_bone = skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, true);
  check(longer_moved.size() > three_joints.size() && moved_bone.size() == three_joints.size() &&
            longer_disc.size() == longer_moved.size(),
        "test costumes: one longer than the disc file, one of the same length");
  fs::path longer_path = length_folder / L"longer.dat";
  write_file(longer_path, longer_moved);
  auto longer_import = host::cosmetics::import_file(longer_path.string());
  check(longer_import.ok && host::cosmetics::select_variant("PlFxNr.dat", longer_import.asset_id, &error),
        "a longer costume with another tree shape imports and can be selected");
  g_disc_bytes = three_joints;   // the disc's own PlFxNr.dat, at offset 0
  g_disc_target = "PlFxNr.dat";
  check(host::cosmetics::online_status_column(longer_import.asset_id, false) ==
            " | online unknown (pass --iso)", "an import has no online verdict without a disc");
  check(host::cosmetics::online_status_column(longer_import.asset_id, true) ==
            " | online off: bone 2: shape differs",
        "status compares a selected import before runtime initialization");
  check(host::cosmetics::disable_target("PlFxNr.dat", &error) &&
            host::cosmetics::online_status_column(longer_import.asset_id, true) ==
                " | online off: bone 2: shape differs",
        "status also compares an unselected import");
  const auto safe_path = length_folder / L"safe.dat";
  write_file(safe_path, three_joints);
  const auto safe_import = host::cosmetics::import_file(safe_path.string());
  check(safe_import.ok && host::cosmetics::online_status_column(safe_import.asset_id, true) ==
            " | online ok", "status accepts an import with the clean disc's skeleton");
  g_disc_target.clear();
  check(host::cosmetics::online_status_column(safe_import.asset_id, true) ==
            " | online off: the standard file could not be read", "status explains a missing disc target");
  check(host::cosmetics::online_status_column(safe_import.asset_id, false) ==
            " | online unknown (pass --iso)", "status comparison does not persist a verdict");
  check(host::cosmetics::select_variant("PlFxNr.dat", longer_import.asset_id, &error),
        "restore longer costume selection after status checks");
  auto longer_fst = one_file_fst(0, (uint32_t)three_joints.size(), "PlFxNr.dat");
  host::cosmetics::apply_to_fst(longer_fst.data(), (uint32_t)longer_fst.size());
  uint32_t file_length = read_be32(longer_fst.data() + 20);
  check(file_length == longer_moved.size() && !host::cosmetics::online_allowed(0),
        "an offline-only costume longer than the disc file gives the file the costume's length");
  {
    // The verdict is in the listing the Mods tab draws, not only in the log.
    const auto listed = host::cosmetics::assets();
    const auto longer = std::find_if(listed.begin(), listed.end(),
        [&](const auto& asset) { return asset.id == longer_import.asset_id; });
    check(longer != listed.end() && !longer->online_allowed && longer->online_message == "bone 2: shape differs",
          "a costume whose tree cannot be lined up is listed as off online, with the reason");
    uint32_t swapped_stages = 7;
    check(host::cosmetics::swapped_online_count(&swapped_stages) == 1 && swapped_stages == 0,
          "one applied costume is counted as swapped online");
  }
  std::vector<uint8_t> offline(file_length), online(file_length, 0xcc);
  check(host::cosmetics::read(0, 0, offline.data(), file_length) == OverrideRead::Success && offline == longer_moved,
        "offline the longer costume is served as it is");
  host::cosmetics::freeze_for_online_session();
  check(host::cosmetics::read(0, 0, online.data(), file_length) == OverrideRead::Success &&
            read_be32(online.data()) == file_length &&
            std::equal(three_joints.begin() + 4, three_joints.end(), online.begin() + 4) &&
            std::all_of(online.begin() + three_joints.size(), online.end(), [](uint8_t b) { return b == 0; }),
        "online the disc's own file is served with the file's length in its length field");
  uint8_t middle[2] = {0xcc, 0xcc};
  check(host::cosmetics::read(0, 2, middle, 2) == OverrideRead::Success &&
            middle[0] == (uint8_t)(file_length >> 8) && middle[1] == (uint8_t)file_length,
        "a read that starts inside the length field gets the same length");
  host::cosmetics::thaw_after_online_session();

  fs::path shorter_path = length_folder / L"shorter.dat";
  write_file(shorter_path, moved_bone);
  auto shorter_import = host::cosmetics::import_file(shorter_path.string());
  check(shorter_import.ok && host::cosmetics::select_variant("PlFxNr.dat", shorter_import.asset_id, &error),
        "a costume with another tree shape imports and can be selected");
  g_disc_bytes = longer_disc;    // now the disc's file is the longer one
  auto shorter_fst = one_file_fst(0, (uint32_t)longer_disc.size(), "PlFxNr.dat");
  host::cosmetics::apply_to_fst(shorter_fst.data(), (uint32_t)shorter_fst.size());
  file_length = read_be32(shorter_fst.data() + 20);
  check(file_length == longer_moved.size() && !host::cosmetics::online_allowed(0),
        "an offline-only costume shorter than the disc file keeps the disc file's length");
  offline.assign(file_length, 0xcc); online.assign(file_length, 0xcc);
  check(host::cosmetics::read(0, 0, offline.data(), file_length) == OverrideRead::Success &&
            read_be32(offline.data()) == file_length &&
            std::equal(moved_bone.begin() + 4, moved_bone.end(), offline.begin() + 4) &&
            std::all_of(offline.begin() + moved_bone.size(), offline.end(), [](uint8_t b) { return b == 0; }),
        "offline the shorter costume is padded and its length field says the file's length");
  host::cosmetics::freeze_for_online_session();
  check(host::cosmetics::read(0, 0, online.data(), file_length) == OverrideRead::Success && online == longer_disc,
        "online the disc's own longer file is served unchanged");
  host::cosmetics::thaw_after_online_session();
  {
    const auto listed = host::cosmetics::assets();
    const auto shorter = std::find_if(listed.begin(), listed.end(),
        [&](const auto& asset) { return asset.id == shorter_import.asset_id; });
    const auto longer = std::find_if(listed.begin(), listed.end(),
        [&](const auto& asset) { return asset.id == longer_import.asset_id; });
    check(shorter != listed.end() && !shorter->online_allowed && !shorter->online_message.empty(),
          "the applied costume carries its own verdict");
    check(longer != listed.end() && longer->online_allowed && longer->online_message.empty(),
          "a costume that is not applied has no verdict");
  }
  // A costume with a moved bone (a rest pose far beyond the old tolerance): offline it is served as
  // installed, online with the standard rest pose copied in (the desktop app's fix), through the
  // online entry's reads (read_online_form) and through read() while online.
  {
    const auto reshaped = skeleton_dat(0x2, 9.0f, false);
    fs::path reshaped_path = length_folder / L"reshaped.dat";
    write_file(reshaped_path, reshaped);
    auto reshaped_import = host::cosmetics::import_file(reshaped_path.string());
    check(reshaped_import.ok && host::cosmetics::select_variant("PlFxNr.dat", reshaped_import.asset_id, &error),
          "a costume with a moved bone imports and can be selected");
    g_disc_bytes = three_joints;
    auto reshaped_fst = one_file_fst(0, (uint32_t)three_joints.size(), "PlFxNr.dat");
    host::cosmetics::apply_to_fst(reshaped_fst.data(), (uint32_t)reshaped_fst.size());
    const uint32_t length = read_be32(reshaped_fst.data() + 20);
    check(length == reshaped.size() && host::cosmetics::online_allowed(0) && host::cosmetics::has_online_form(0),
          "a reshaped costume is used online, in a form of its own");
    std::vector<uint8_t> off(length), on(length), form(length);
    check(host::cosmetics::read(0, 0, off.data(), length) == OverrideRead::Success && off == reshaped,
          "offline the reshaped costume is served as installed");
    check(host::cosmetics::read_online_form(0, 0, form.data(), length) == OverrideRead::Success && form == three_joints,
          "its online form has the standard rest pose on every joint");
    host::cosmetics::freeze_for_online_session();
    check(host::cosmetics::read(0, 0, on.data(), length) == OverrideRead::Success && on == three_joints,
          "online the fixed form is served");
    host::cosmetics::thaw_after_online_session();
    const auto listed = host::cosmetics::assets();
    const auto item = std::find_if(listed.begin(), listed.end(),
        [&](const auto& asset) { return asset.id == reshaped_import.asset_id; });
    check(item != listed.end() && item->online_allowed && item->online_message == "3 joints match, 1 take the standard rest pose",
          "the reshaped costume is listed as on online, saying its rest pose is replaced");
  }
  // A costume that only changes how joints are drawn keeps the standard skeleton: it stays on.
  const auto same_skeleton = skeleton_dat(0x2 | 0x10 | 0x40000, 5.0f, false);
  fs::path matching_path = length_folder / L"matching.dat";
  write_file(matching_path, same_skeleton);
  auto matching_import = host::cosmetics::import_file(matching_path.string());
  check(matching_import.ok && host::cosmetics::select_variant("PlFxNr.dat", matching_import.asset_id, &error),
        "a costume with the standard skeleton imports and can be selected");
  g_disc_bytes = three_joints;
  auto matching_fst = one_file_fst(0, (uint32_t)three_joints.size(), "PlFxNr.dat");
  host::cosmetics::apply_to_fst(matching_fst.data(), (uint32_t)matching_fst.size());
  {
    const auto listed = host::cosmetics::assets();
    const auto matching = std::find_if(listed.begin(), listed.end(),
        [&](const auto& asset) { return asset.id == matching_import.asset_id; });
    check(matching != listed.end() && matching->online_allowed && matching->online_message == "3 joints match",
          "a costume with the standard skeleton is listed as on online, with the joint count");
    check(host::cosmetics::swapped_online_count() == 0 && host::cosmetics::online_allowed(0),
          "nothing is counted as swapped when every applied costume stays on");
  }
  // A costume that changes how a bone's matrix is made (a quaternion rotation, a non-visual flag) or
  // gives a bone a constraint: an opponent's machine refuses either (the peer rule), so online this
  // machine plays the standard costume too (costume_online_fix, 2026-11-25); offline the skin as installed.
  for (const bool constraint : {false, true}) {
    const auto odd = constraint ? skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, false, false, 0, true)
                                : skeleton_dat(0x2 | 0x20000, 5.0f, false);
    const std::string what = constraint ? "a bone constraint" : "a non-visual bone flag";
    const fs::path odd_path = length_folder / (constraint ? L"constraint.dat" : L"quaternion.dat");
    write_file(odd_path, odd);
    const auto odd_import = host::cosmetics::import_file(odd_path.string());
    if (constraint) {
      // A constraint is data the structure check does not read (model_check.h): the costume is listed
      // as one that cannot be used, with the reason, and is never served, offline either.
      check(odd_import.ok && !host::cosmetics::select_variant("PlFxNr.dat", odd_import.asset_id, &error),
            "a costume with a bone constraint imports and cannot be selected");
      const auto all = host::cosmetics::assets();
      const auto it = std::find_if(all.begin(), all.end(), [&](const auto& asset) { return asset.id == odd_import.asset_id; });
      check(it != all.end() && !it->available && it->availability_message.find("constraint") != std::string::npos,
            ("the costume with a bone constraint is listed as unusable with the reason: " +
             (it != all.end() ? it->availability_message : std::string("not listed"))).c_str());
      std::vector<uint8_t> fixed;
      std::string detail;
      check(!host::cosmetics::costume_online_form(three_joints, odd, &fixed, &detail) && fixed.empty(),
            ("costume_online_form refuses a bone constraint (" + detail + ")").c_str());
      continue;
    }
    check(odd_import.ok && host::cosmetics::select_variant("PlFxNr.dat", odd_import.asset_id, &error),
          ("a costume with " + what + " imports and can be selected").c_str());
    g_disc_bytes = three_joints;
    auto odd_fst = one_file_fst(0, (uint32_t)three_joints.size(), "PlFxNr.dat");
    host::cosmetics::apply_to_fst(odd_fst.data(), (uint32_t)odd_fst.size());
    const uint32_t length = read_be32(odd_fst.data() + 20);
    check(length == std::max(odd.size(), three_joints.size()) && !host::cosmetics::online_allowed(0) &&
              !host::cosmetics::has_online_form(0),
          ("a costume with " + what + " has no online form").c_str());
    std::vector<uint8_t> off(length), on(length);
    check(host::cosmetics::read(0, 0, off.data(), length) == OverrideRead::Success &&
              std::equal(odd.begin() + 4, odd.end(), off.begin() + 4),
          ("offline the costume with " + what + " is served as installed").c_str());
    host::cosmetics::freeze_for_online_session();
    check(host::cosmetics::read(0, 0, on.data(), length) == OverrideRead::Success &&
              std::equal(three_joints.begin() + 4, three_joints.end(), on.begin() + 4),
          ("online the costume with " + what + " is the disc's own file on this machine too").c_str());
    host::cosmetics::thaw_after_online_session();
    const auto listed = host::cosmetics::assets();
    const auto item = std::find_if(listed.begin(), listed.end(), [&](const auto& asset) { return asset.id == odd_import.asset_id; });
    const std::string reason = constraint ? "bone 1: has a constraint" : "bone 0: settings differ";
    check(item != listed.end() && !item->online_allowed && item->online_message == reason,
          ("the costume with " + what + " is listed as off online: " + (item != listed.end() ? item->online_message : std::string("not listed"))).c_str());
    std::vector<uint8_t> fixed;
    std::string detail;
    check(!host::cosmetics::costume_online_form(three_joints, odd, &fixed, &detail) && fixed.empty(),
          ("costume_online_form refuses " + what + " (" + detail + ")").c_str());
  }
  check(host::cosmetics::online_reason_short("Skeleton joint 4 rest pose differs from the vanilla costume (rotated, moved).") == "bone 4: rest pose differs (rotated, moved)" &&
            host::cosmetics::online_reason_short("Skeleton joint 7 flags differ from the vanilla costume.") == "bone 7: settings differ" &&
            host::cosmetics::online_reason_short("Skeleton joint 9 hierarchy differs from the vanilla costume.") == "bone 9: shape differs" &&
            host::cosmetics::online_reason_short("Skeleton joint count differs from the vanilla costume (62 instead of 61).") == "bone count differs (62 instead of 61)" &&
            host::cosmetics::online_reason_short("61 joints match") == "61 joints match" &&
            host::cosmetics::online_reason_short("Skeleton joint 3 class name differs from the vanilla costume (the game builds a joint by its class).") == "bone 3: class differs" &&
            host::cosmetics::online_reason_short("Skeleton joint 5 carries a constraint (robj); vanilla costume joints have none.") == "bone 5: has a constraint" &&
            host::cosmetics::online_reason_short("Unknown joint root PlyFox5K_Extra_joint (the standard file has no such root).") == "extra joint root" &&
            host::cosmetics::online_reason_short("Something else.") == "Something else",
        "the short reason names the difference");
  g_disc_bytes.clear();

  // Portraits and stock icons with no costume file. The name of a picture can say its costume.
  {
    using host::cosmetics::testing::portrait_slot_from_name;
    std::string slot, kind;
    check(portrait_slot_from_name("PlFxGr stock.png", &slot, &kind) && slot == "PlFxGr.dat" && kind == "stock",
          "a picture named by the costume's file code is a stock icon for that costume");
    check(portrait_slot_from_name("Fox Green.png", &slot, &kind) && slot == "PlFxGr.dat" && kind == "csp",
          "a picture named by fighter and color is that costume's portrait");
    check(portrait_slot_from_name("captain falcon red csp.png", &slot, &kind) && slot == "PlCaRe.dat" && kind == "csp",
          "a two-word fighter name is read as one fighter");
    check(portrait_slot_from_name("Falco_Blue.png", &slot, &kind) && slot == "PlFcBu.dat",
          "Falco is not read as Falcon");
    check(portrait_slot_from_name("Dr Mario default.png", &slot, &kind) && slot == "PlDrNr.dat",
          "Dr. Mario is not read as Mario, and default is the first costume");
    check(portrait_slot_from_name("csp/Marth/White.png", &slot, &kind) && slot == "PlMsWh.dat",
          "folder names count as part of a picture's name");
    check(portrait_slot_from_name("Young Link black.png", &slot, &kind) && slot == "PlClBk.dat",
          "Young Link is not read as Link");
    check(!portrait_slot_from_name("Fox Blue.png", &slot, &kind), "a color the fighter does not have names no costume");
    check(!portrait_slot_from_name("Fox.png", &slot, &kind), "a fighter with no color names no costume");
    check(!portrait_slot_from_name("Mario and Luigi red.png", &slot, &kind), "two fighters name no costume");
    check(!portrait_slot_from_name("readme.png", &slot, &kind), "an unrelated name names no costume");
  }
  // Which retail texture a costume's picture replaces. The hashes are the retail NTSC 1.02
  // textures at frame column + 30 * costume of the portrait and stock icon animations.
  {
    namespace nc = gx::texture_replacements::native_companions;
    auto one = [](const char* kind, const char* target) {
      auto found = nc::identities(kind, target);
      return found.size() == 1 ? found[0] : nc::Identity{};
    };
    // The portrait table is packed and its last 13 entries are not in column order.
    check(one("csp", "PlCaBu.dat").tex == 0xcbdcafb99d9a68e1ull, "Captain Falcon's blue portrait is its own texture");
    check(one("csp", "PlPrYe.dat").tex == 0x5e1e74f0a5666906ull, "Jigglypuff's fifth portrait is its own texture");
    check(one("csp", "PlCaGr.dat").tex == 0xcafa49cf41691873ull && one("csp", "PlCaNr.dat").tex == 0xd46c9af694a6fe76ull,
          "portraits the table has in column order keep their textures");
    check(one("csp", "PlMsWh.dat").tex == 0x688145fe5c90aabfull && one("csp", "PlKbWh.dat").tex == 0xdf8057c0d6820cbaull &&
              one("csp", "PlYsAq.dat").tex == 0x5bb2be668712dfc1ull,
          "the other portraits past the fourth costume are their own textures");
    // The stock table has 26 columns a costume (Sheik is the last), not the portraits' 25.
    check(one("stock", "PlCaNr.dat").tex == 0xd42ea081a61c4adcull && one("stock", "PlCaGy.dat").tex == 0x1f32ae66d4886dcbull &&
              one("stock", "PlFxGr.dat").tex == 0xf9e2c8c1f7328ccdull && one("stock", "PlCaBu.dat").tex == 0xf655b41f0359df60ull,
          "a stock icon of a later costume is its own texture");
    check(!one("stock", "PlCaGy.dat").needs_tlut, "a stock icon with an image of its own needs no palette to tell it apart");
    const auto young_red = one("stock", "PlClRe.dat"), young_blue = one("stock", "PlClBu.dat");
    check(young_red.tex == young_blue.tex && young_red.needs_tlut && young_blue.needs_tlut &&
              young_red.tlut == 0xc64209e07041e51dull && young_blue.tlut == 0x332d5996bd41fe9cull,
          "two costumes that share a stock image are told apart by palette");
    check(one("stock", "PlSkNr.dat").tex == 0x6973293830927135ull && one("stock", "PlSkNr.dat").tex != one("stock", "PlZdNr.dat").tex &&
              one("csp", "PlSkNr.dat").tex == one("csp", "PlZdNr.dat").tex && one("csp", "PlZdNr.dat").tex != 0,
          "Sheik has her own stock icon and Zelda's portrait");
    check(one("stock", "PlNnYe.dat").tex == one("stock", "PlPpGr.dat").tex && one("csp", "PlNnWh.dat").tex == one("csp", "PlPpRe.dat").tex,
          "Nana's pictures are the Ice Climbers' at the same costume");
    check(nc::identities("csp", "PlGwNr.dat").size() == 4 && nc::identities("stock", "PlGwNr.dat").size() == 4,
          "Mr. Game & Watch's one costume file covers his four selector cells");
    check(nc::identities("csp", "PlFxBu.dat").empty() && nc::identities("preview", "PlFxGr.dat").empty(),
          "an unknown costume or kind has no texture");
    bool distinct = true;
    for (const auto& a : nc::kSlots)
      for (const auto& b : nc::kSlots) {
        if (&a == &b) continue;
        if (a.csp_hash && a.csp_hash == b.csp_hash) distinct = false;
        if (a.stock_hash == b.stock_hash && a.stock_tlut_hash == b.stock_tlut_hash) distinct = false;
      }
    check(distinct && std::size(nc::kSlots) == 123, "every costume has a portrait and a stock identity of its own");

    auto name = nc::parse_texture_name("tex1_136x188_cbdcafb99d9a68e1_0123456789abcdef_9");
    check(name.ok && !name.stock && name.tex == 0xcbdcafb99d9a68e1ull && name.has_tlut && name.tlut == 0x0123456789abcdefull,
          "a portrait's texture name gives its image and palette hashes");
    name = nc::parse_texture_name("tex1_24x24_52300b4c906938c3_332d5996bd41fe9c_8");
    check(name.ok && name.stock && name.tex == young_blue.tex && name.has_tlut && name.tlut == young_blue.tlut,
          "a stock icon's texture name gives its image and palette hashes");
    name = nc::parse_texture_name("tex1_24x24_m_1f32ae66d4886dcb_2817b39e889e22ef_8");
    check(name.ok && name.stock && name.tex == 0x1f32ae66d4886dcbull && name.has_tlut,
          "the mipmapped spelling of a texture name is read too");
    name = nc::parse_texture_name("tex1_24x24_1f32ae66d4886dcb_8");
    check(name.ok && name.stock && !name.has_tlut, "a name with no palette hash still gives the image hash");
    check(!nc::parse_texture_name("tex1_32x32_1f32ae66d4886dcb_8").ok && !nc::parse_texture_name("tex1_24x24_xyz_8").ok,
          "other textures are not portraits or stock icons");
  }
  {
    // The picker lists a fighter's costumes in the order the game cycles through them.
    const auto slots = host::cosmetics::costume_slots();
    const char* falcon[] = {"PlCaNr.dat", "PlCaGy.dat", "PlCaRe.dat", "PlCaWh.dat", "PlCaGr.dat", "PlCaBu.dat"};
    bool in_order = slots.size() >= 6;
    for (size_t i = 0; in_order && i < 6; ++i) in_order = slots[i].target_path == falcon[i];
    check(in_order, "Captain Falcon's costumes are listed in the game's order");
  }
  fs::path picture_folder = folder / L"pictures";
  fs::create_directories(picture_folder, ec);
  host::cosmetics::configure((picture_folder / L"port-settings.ini").string());
  check(host::cosmetics::costume_slots().size() == 124 && host::cosmetics::costume_slots()[0].target_path == "PlCaNr.dat",
        "the slot picker lists every costume of the game");
  fs::path portrait_path = picture_folder / L"anything.png";
  write_file(portrait_path, png(136, 188));
  auto portrait_import = host::cosmetics::import_portrait(portrait_path.string(), "PlFxGr.dat", "csp");
  auto picture_assets = host::cosmetics::assets();
  check(portrait_import.ok && picture_assets.size() == 1 && picture_assets[0].kind == "character_portrait" &&
            picture_assets[0].target_path == "PlFxGr.dat#portrait" && picture_assets[0].selected &&
            picture_assets[0].character == "Fox" && picture_assets[0].costume == "Green",
        "a portrait for a chosen costume becomes its own selected entry");
  check(!host::cosmetics::import_portrait(portrait_path.string(), "PlFxBu.dat", "csp").ok,
        "a costume the game does not have is refused");
  constexpr uint32_t picture_start = 0x00400000;
  auto picture_fst = one_file_fst(picture_start, 0x40, "PlFxGr.dat");
  host::cosmetics::apply_to_fst(picture_fst.data(), (uint32_t)picture_fst.size());
  uint8_t picture_probe[4]{};
  auto pictures_active = host::cosmetics::active_companions();
  check(read_be32(picture_fst.data() + 20) == 0x40 &&
            host::cosmetics::read(picture_start, 0, picture_probe, sizeof picture_probe) == OverrideRead::NotOverridden,
        "a portrait entry replaces no disc file");
  check(pictures_active.size() == 1 && pictures_active[0].kind == "csp" && pictures_active[0].target_path == "PlFxGr.dat" &&
            host::cosmetics::session_profile().active_assets == 1,
        "the portrait reaches the renderer for its costume");
  // The stock icon joins the same entry, here through its file name.
  fs::path stock_path = picture_folder / L"Fox Green stock.png";
  write_file(stock_path, png(24, 24));
  auto stock_import = host::cosmetics::import_file(stock_path.string());
  check(stock_import.ok && stock_import.asset_id == portrait_import.asset_id && host::cosmetics::assets().size() == 1,
        "a stock icon named for the costume joins the costume's entry");
  host::cosmetics::apply_to_fst(picture_fst.data(), (uint32_t)picture_fst.size());
  pictures_active = host::cosmetics::active_companions();
  check(pictures_active.size() == 2, "portrait and stock icon are both active");
  // A skin with its own portrait: the skin's picture shows; the slot's added picture fills in only
  // where a skin brings none.
  fs::path skin_zip = picture_folder / L"skin.zip";
  write_file(skin_zip, stored_zip({{"PlFxGr.dat", dat}, {"skin csp.png", png(136, 188)}}));
  auto skin_import = host::cosmetics::import_file(skin_zip.string());
  check(skin_import.ok && host::cosmetics::select_variant("PlFxGr.dat", skin_import.asset_id, &error),
        "a skin with its own portrait imports beside the costume's portrait entry");
  host::cosmetics::apply_to_fst(picture_fst.data(), (uint32_t)picture_fst.size());
  pictures_active = host::cosmetics::active_companions();
  size_t fox_portraits = 0; bool own_wins = false;
  for (const auto& item : pictures_active)
    if (item.kind == "csp" && item.target_path == "PlFxGr.dat") {
      ++fox_portraits; own_wins = item.path.find("portrait-PlFxGr") != std::string::npos;
    }
  check(fox_portraits == 1 && !own_wins, "a skin that brings its own portrait shows it over the slot's added one");
  check(host::cosmetics::disable_target("PlFxGr.dat#portrait", &error), "the portrait entry can be switched off");
  host::cosmetics::apply_to_fst(picture_fst.data(), (uint32_t)picture_fst.size());
  pictures_active = host::cosmetics::active_companions();
  fox_portraits = 0; own_wins = false;
  for (const auto& item : pictures_active)
    if (item.kind == "csp" && item.target_path == "PlFxGr.dat") {
      ++fox_portraits; own_wins = item.path.find("portrait-PlFxGr") != std::string::npos;
    }
  check(fox_portraits == 1 && !own_wins, "with the portrait entry off the skin's own portrait is used again");
  check(host::cosmetics::cli::known_slot(host::cosmetics::assets(), "PlFxGr.dat#portrait") &&
            !host::cosmetics::cli::known_slot(host::cosmetics::assets(), "PlFxGr.dat#unknown"),
        "slot validation recognizes exact catalog keys");
  check(host::cosmetics::online_status_column(portrait_import.asset_id, true).empty(),
        "portrait status has no online column");
  host::cosmetics::configure((picture_folder / L"port-settings.ini").string());
  bool skin_selected = false, portrait_selected = false;
  for (const auto& item : host::cosmetics::assets()) {
    if (item.id == skin_import.asset_id) skin_selected = item.selected;
    if (item.id == portrait_import.asset_id) portrait_selected = item.selected;
  }
  check(skin_selected && !portrait_selected && host::cosmetics::profile_enabled(),
        "deselecting one slot persists and preserves another selection and the enabled profile");
  // A ZIP of pictures and no costume file.
  fs::path pack_path = picture_folder / L"pack.zip";
  write_file(pack_path, stored_zip({{"Fox Orange.png", png(136, 188)}, {"csp/PlMsWh csp.png", png(136, 188)},
                                    {"readme.png", png(8, 8)}}));
  const size_t before_pack = host::cosmetics::assets().size();
  auto pack_import = host::cosmetics::import_file(pack_path.string());
  check(pack_import.ok && host::cosmetics::assets().size() == before_pack + 2 &&
            pack_import.message.find("2 of 3") != std::string::npos,
        "a ZIP of pictures sets each one whose name identifies a costume and reports the rest");
  fs::path nameless = picture_folder / L"cool.png";
  write_file(nameless, png(136, 188));
  check(!host::cosmetics::import_file(nameless.string()).ok, "a picture whose name names no costume is refused with advice");

  // Character select L / R: a skin is picked and published while the game runs, with no restart.
  {
    using host::cosmetics::OverrideRead;
    host::cosmetics::thaw_after_online_session();
    host::cosmetics::set_online_probe(nullptr);
    fs::path live_folder = folder / L"live-skins";
    fs::create_directories(live_folder, ec);
    host::cosmetics::configure((live_folder / L"port-settings.ini").string());
    const auto retail_default = skeleton_dat(0x2, 5.0f, false);
    const auto alt_l = skeleton_dat(0x2 | 0x10, 5.0f, false);   // drawing flag only: stays on online
    // A bone hung elsewhere in the tree: off online.
    const auto moved = skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, true);
    // A moved bone and unused bytes after the joints: a longer file, played online with the
    // standard rest pose (longer_standard).
    const auto longer = skeleton_dat(0x2, 5.25f, false, "PlyFox5K_Share_joint", false, false, false, 0x40);
    const auto longer_standard = skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, false, false, 0x40);
    constexpr uint32_t retail_default_at = 0x100;
    g_disc_bytes.assign(0x400, 0);
    std::copy(retail_default.begin(), retail_default.end(), g_disc_bytes.begin() + retail_default_at);
    g_disc_table = {{"PlFxNr.dat", {retail_default_at, (uint32_t)retail_default.size()}}};
    const auto left_path = live_folder / L"left.dat";
    const auto moved_path = live_folder / L"moved.dat";
    write_file(left_path, alt_l);
    write_file(moved_path, moved);
    const auto left = host::cosmetics::import_file(left_path.string());
    const auto reparented = host::cosmetics::import_file(moved_path.string());
    fs::path import_path = live_folder / L"mine.dat";
    write_file(import_path, longer);
    auto mine = host::cosmetics::import_file(import_path.string());
    const auto& left_id = left.asset_id;
    const auto& moved_id = reparented.asset_id;
    check(left.ok && reparented.ok && mine.ok && longer.size() > retail_default.size(),
          "the slot has three installed skins");

    // The game starts with the standard costume.
    check(host::cosmetics::disable_target("PlFxNr.dat", &error), "start on the standard costume after importing");
    auto fst = one_file_fst(retail_default_at, (uint32_t)retail_default.size(), "PlFxNr.dat");
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    std::vector<uint8_t> served(longer.size());
    check(host::cosmetics::read(retail_default_at, 0, served.data(), 4) == OverrideRead::NotOverridden,
          "nothing is overridden before a skin is picked");

    // A live pick: saved, no restart asked, and served after the slot is published again.
    check(host::cosmetics::select_variant_live("PlFxNr.dat", left_id, &error), "a skin can be picked live");
    check(host::cosmetics::last_message().find("restart") == std::string::npos, "a live pick asks for no restart");
    auto published = host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxNr.dat");
    check(published.ok && published.files.size() == 1 && published.files[0].fst_index == 1 &&
              published.files[0].vanilla_start == retail_default_at && published.files[0].overridden &&
              published.files[0].online_allowed && published.files[0].asset_id == left_id &&
              published.files[0].length == alt_l.size(),
          "publishing the slot again reports its file as served by the picked skin");
    served.assign(alt_l.size(), 0);
    check(host::cosmetics::read(retail_default_at, 0, served.data(), (uint32_t)served.size()) == OverrideRead::Success &&
              served == alt_l && host::cosmetics::applied_asset(retail_default_at) == left_id,
          "the slot serves the picked skin's bytes");
    check(!host::cosmetics::pending_restart(), "nothing waits for a restart after a live pick");

    // Another skin, longer than the disc's file: the bytes switch and the table gets the new length.
    check(host::cosmetics::select_variant_live("PlFxNr.dat", mine.asset_id, &error), "another skin can be picked live");
    published = host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxNr.dat");
    served.assign(longer.size(), 0);
    check(published.ok && published.files.size() == 1 && published.files[0].asset_id == mine.asset_id &&
              published.files[0].length == longer.size() && read_be32(fst.data() + 20) == longer.size() &&
              host::cosmetics::read(retail_default_at, 0, served.data(), (uint32_t)served.size()) == OverrideRead::Success &&
              served == longer,
          "the served bytes switch to the new skin and the table carries its length");
    // Its rest pose is not the standard one: the caller gives it the online entry, which serves the
    // skin with the standard rest pose; offline it stays as installed.
    check(published.files.size() == 1 && published.files[0].online_allowed && published.files[0].online_form &&
              host::cosmetics::online_allowed(retail_default_at) && host::cosmetics::has_online_form(retail_default_at),
          "a skin with a moved bone is reported as on online, in a form of its own, for the caller's online entry");
    host::cosmetics::set_online_probe([] { return true; });
    served.assign(longer.size(), 0);
    check(host::cosmetics::read(retail_default_at, 0, served.data(), (uint32_t)served.size()) == OverrideRead::Success &&
              served == longer_standard,
          "online the slot serves the skin with the standard rest pose");

    // The online rule for live picks: any skin whose skeleton can be lined up, or the standard costume.
    check(!host::cosmetics::select_variant_live("PlFxNr.dat", moved_id, &error),
          "online, a skin incompatible with online play cannot be picked");
    check(host::cosmetics::select_variant_live("PlFxNr.dat", left_id, &error),
          "online, a skin that stays on online can be picked");
    check(host::cosmetics::select_variant_live("PlFxNr.dat", mine.asset_id, &error),
          "online, an import with a moved bone can be picked");
    check(host::cosmetics::select_variant_live("PlFxNr.dat", "", &error), "online, the standard costume can be picked");
    host::cosmetics::freeze_for_online_session();
    check(host::cosmetics::select_variant_live("PlFxNr.dat", left_id, &error) &&
              host::cosmetics::select_variant_live("PlFxNr.dat", "", &error),
          "between the games of a set a skin may be picked again, as a color may");
    host::cosmetics::thaw_after_online_session();

    // Back to the standard costume: the disc's file and its length again.
    published = host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxNr.dat");
    check(published.ok && published.files.size() == 1 && !published.files[0].overridden &&
              published.files[0].length == retail_default.size() && read_be32(fst.data() + 20) == retail_default.size() &&
              host::cosmetics::read(retail_default_at, 0, served.data(), 4) == OverrideRead::NotOverridden,
          "the standard costume puts the disc's file and length back");

    // Cycling online steps over the skin that is off online: standard, the alt L skin, the import,
    // standard.
    auto step = host::cosmetics::cycle_slot_live("PlFxNr.dat", 1);
    check(step.ok && step.changed && step.asset_id == left_id && step.previous_id.empty() && step.name == "left",
          "online, L / R goes from the standard costume to a skin that stays on");
    step = host::cosmetics::cycle_slot_live("PlFxNr.dat", 1);
    check(step.ok && step.changed && step.asset_id == mine.asset_id && step.previous_id == left_id,
          "then to the import with a moved bone, over the one that is off online");
    step = host::cosmetics::cycle_slot_live("PlFxNr.dat", 1);
    check(step.ok && step.changed && step.asset_id.empty() && step.previous_id == mine.asset_id && step.name == "Standard",
          "and then back to the standard costume");
    // Offline every skin is a step, and both directions come back around.
    host::cosmetics::set_online_probe(nullptr);
    std::map<std::string, bool> seen;
    for (int i = 0; i < 4; ++i) {
      step = host::cosmetics::cycle_slot_live("PlFxNr.dat", 1);
      check(step.ok && step.changed, "offline, every press picks another choice");
      seen[step.asset_id] = true;
    }
    check(seen.size() == 4 && step.asset_id.empty(), "four presses visit the three skins and return to the standard costume");
    step = host::cosmetics::cycle_slot_live("PlFxNr.dat", -1);
    const std::string last = step.asset_id;
    step = host::cosmetics::cycle_slot_live("PlFxNr.dat", 1);
    check(!last.empty() && step.asset_id.empty(), "the other direction steps back the same way");
    check(!host::cosmetics::cycle_slot_live("PlFxGr.dat", 1).changed, "a costume with no skins has nothing to cycle");

    // Source Port L/R can reach imports in every native color slot. Returning from another
    // color must follow the actual on-screen costume, rather than another slot's saved choice.
    check(host::cosmetics::select_variant_live("PlFxNr.dat", "", &error), "start fighter cycling on standard Fox");
    std::map<std::string, bool> fighter_seen;
    int color = 0;
    for (int i = 0; i < 7; ++i) {
      const auto choice = host::cosmetics::cycle_character_live(2, color, 1);
      check(choice.pick.ok && choice.pick.changed && choice.costume >= 0 && choice.costume < 4,
            "every fighter cycle gives the game the real native costume index");
      color = choice.costume;
      check(choice.target == host::cosmetics::costume_slot_file(2, color), "cycled model keeps its original costume slot");
      fighter_seen[std::to_string(color) + ":" + choice.pick.asset_id] = true;
    }
    check(fighter_seen.size() == 7 && color == 0, "all three installed skins and four native colors cycle once before wrapping");
    auto back = host::cosmetics::cycle_character_live(2, color, -1);
    check(back.pick.changed && back.costume == 3, "reverse cycling wraps to the last native color");
    back = host::cosmetics::cycle_character_live(2, back.costume, 1);
    check(back.pick.changed && back.costume == 0 && back.pick.asset_id.empty(), "reversing direction returns to the same choice");
    back = host::cosmetics::cycle_character_live(2, 3, -1, 1u);
    check(back.pick.changed && back.costume == 0, "colors occupied by another player are skipped");
    host::cosmetics::set_online_probe([] { return true; });
    check(!host::cosmetics::cycle_character_live(2, 0, 1).pick.changed, "fighter-wide cycling cannot change an online color");
    host::cosmetics::set_online_probe(nullptr);
    host::cosmetics::freeze_for_online_session();
    check(!host::cosmetics::cycle_character_live(2, 0, 1).pick.changed, "fighter cycling cannot change a queued online profile");
    host::cosmetics::thaw_after_online_session();
    check(!host::cosmetics::cycle_character_live(26, 0, 1).pick.changed, "added fighters do not borrow another fighter's skins");
    check(!host::cosmetics::cycle_character_live(1, 0, 1).pick.changed, "a fighter without installed skins leaves L/R alone");
    const auto from_extra = host::cosmetics::cycle_character_live(2, 6, 1);
    check(from_extra.pick.changed && from_extra.costume >= 0 && from_extra.costume < 4,
          "an m-ex added color can enter the installed-skin cycle on a real native slot");

    // The character select's fighter numbers and costume order.
    check(host::cosmetics::costume_slot_file(2, 0) == "PlFxNr.dat" && host::cosmetics::costume_slot_file(2, 3) == "PlFxGr.dat" &&
              host::cosmetics::costume_slot_file(2, 4).empty() && host::cosmetics::costume_slot_file(14, 1) == "PlPpGr.dat" &&
              host::cosmetics::costume_slot_file(0, 1) == "PlCaGy.dat" && host::cosmetics::costume_slot_file(26, 0).empty(),
          "a fighter number and costume index name the costume's file");
    g_disc_table.clear(); g_disc_bytes.clear();
  }

  // Optional pause-screen packs keep both supplied styles and their text texture in the cosmetic
  // profile. Only the selected archive is served, including after a restart and online.
  {
    host::cosmetics::thaw_after_online_session();
    host::cosmetics::set_online_probe(nullptr);
    const fs::path pause_folder = folder / L"pause-screens";
    fs::create_directories(pause_folder, ec);
    const fs::path settings = pause_folder / L"settings.ini";
    host::cosmetics::configure(settings.string());
    const auto keep_hud = pause_screen_dat(), no_hud = pause_screen_dat(true);
    const fs::path pack = pause_folder / L"Minimal-pause-screen.zip";
    write_file(pack, stored_zip({{"GmPause.usd", keep_hud}, {"GmPauseNoHUD.usd", no_hud},
        {"Pause Text HD Texture/tex1_108x20_c68e0bb8472069de_14.png", png(432, 80)},
        {"preview1.png", png(1920, 1080)}, {"README.txt", {'t','e','x','t'}}}));
    const auto imported = host::cosmetics::import_file(pack.string());
    auto assets = host::cosmetics::assets();
    if (!imported.ok) std::fprintf(stderr, "pause pack import: %s\n", imported.message.c_str());
    check(imported.ok && assets.size() == 2 &&
              std::none_of(assets.begin(), assets.end(), [](const auto& a) { return a.selected; }),
          "a two-style pause pack imports both choices without silently enabling either");
    std::string no_hud_id;
    for (const auto& asset : assets) if (asset.name.find("no pause overlay") != std::string::npos) no_hud_id = asset.id;
    check(!no_hud_id.empty() && host::cosmetics::select_variant("GmPause.usd", no_hud_id, &error),
          "the no-HUD pause style can be selected independently of stage and character skins");
    host::cosmetics::configure(settings.string());
    g_disc_target = "GmPause.usd"; g_disc_bytes = keep_hud;
    auto fst = one_file_fst(0, (uint32_t)keep_hud.size(), g_disc_target);
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    std::vector<uint8_t> served(no_hud.size());
    check(host::cosmetics::read(0, 0, served.data(), (uint32_t)served.size()) == host::cosmetics::OverrideRead::Success && served == no_hud,
          "after reload, the selected pause DAT is served without altering its model data");
    const auto pictures = host::cosmetics::active_companions();
    check(pictures.size() == 1 && pictures[0].kind == "pause_text" && pictures[0].target_path == "GmPause.usd",
          "the pause label's HD texture accompanies only the selected pause-screen style");
    check(host::cosmetics::import_file(pack.string()).ok && host::cosmetics::assets().size() == 2,
          "reimporting the pause pack is idempotent");
    check(host::cosmetics::restore_vanilla(&error), "pause style can be restored to Vanilla");
    fst = one_file_fst(0, (uint32_t)keep_hud.size(), g_disc_target);
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    check(host::cosmetics::read(0, 0, served.data(), 4) == host::cosmetics::OverrideRead::NotOverridden &&
              host::cosmetics::active_companions().empty(), "Restore Vanilla removes the pause archive and HD label together");
    const fs::path malformed_pack = pause_folder / L"malformed.zip";
    auto missing_joint = no_hud;
    be32(missing_joint, 32 + 0x140 + 8, 0xFFFFFFF0);
    write_file(malformed_pack, stored_zip({{"GmPause.usd", keep_hud}, {"GmPauseNoHUD.usd", missing_joint}}));
    check(!host::cosmetics::import_file(malformed_pack.string()).ok && host::cosmetics::assets().size() == 2,
          "a malformed second pause style cannot partially change the catalog");
    auto cycle = no_hud; be32(cycle, 32 + 0x180 + 12, 0x140);
    write_file(pause_folder / L"GmPause.usd", cycle);
    check(!host::cosmetics::import_file((pause_folder / L"GmPause.usd").string()).ok,
          "pause archives with cyclic controls joints are refused");
    write_file(malformed_pack, stored_zip({{"GmPause.usd", keep_hud}, {"PlFxNr.dat", skeleton_dat(2, 5, false)}}));
    check(!host::cosmetics::import_file(malformed_pack.string()).ok,
          "a ZIP cannot smuggle unrelated costume or gameplay DATs into a pause-screen import");
    g_disc_target.clear(); g_disc_bytes.clear();
  }

  // Voice mods: a skin's own fighter sound bank, one zip per mod (docs/voice-mods.md).
  {
    using host::cosmetics::OverrideRead;
    host::cosmetics::thaw_after_online_session();
    host::cosmetics::set_online_probe(nullptr);
    fs::path voice_folder = folder / L"voice-mods";
    fs::create_directories(voice_folder, ec);
    host::cosmetics::configure((voice_folder / L"port-settings.ini").string());
    auto text_bytes = [](const std::string& text) { return std::vector<uint8_t>(text.begin(), text.end()); };
    auto listed = [](const std::string& id) {
      for (const auto& item : host::cosmetics::assets()) if (item.id == id) return item;
      return host::cosmetics::AssetInfo{};
    };

    // The disc: Fox's English bank (50 sounds from id 516), his Japanese bank (54 from id 519) and
    // two of his costumes.
    const std::vector<uint32_t> us_stereo{30, 31}, jp_stereo{0, 34, 35};
    const auto disc_us = sound_bank(50, 516, us_stereo, 0x11), disc_jp = sound_bank(54, 519, jp_stereo, 0x12);
    const auto green_retail = skeleton_dat(0x2, 5.0f, false, "PlyFox5KGr_Share_joint");
    const auto default_retail = skeleton_dat(0x2, 5.0f, false);
    constexpr uint32_t us_at = 0x1000, jp_at = 0x4000, green_at = 0x7000, default_at = 0x7800;
    g_disc_bytes.assign(0x8000, 0);
    std::copy(disc_us.begin(), disc_us.end(), g_disc_bytes.begin() + us_at);
    std::copy(disc_jp.begin(), disc_jp.end(), g_disc_bytes.begin() + jp_at);
    std::copy(green_retail.begin(), green_retail.end(), g_disc_bytes.begin() + green_at);
    std::copy(default_retail.begin(), default_retail.end(), g_disc_bytes.begin() + default_at);
    g_disc_table = {{"PlFxGr.dat", {green_at, (uint32_t)green_retail.size()}},
                    {"PlFxNr.dat", {default_at, (uint32_t)default_retail.size()}}};
    check(disc_us.size() < 0x3000 && disc_jp.size() < 0x3000, "the fixture banks fit their place on the test disc");

    // A bank's own header says which fighter bank it is, and what is wrong with it.
    std::string bank_name, language, why;
    check(host::cosmetics::testing::inspect_bank(disc_us, &bank_name, &language, &why) && bank_name == "fox.ssm" &&
              language == "English",
          "a bank with Fox's English sounds is recognised as fox.ssm");
    check(host::cosmetics::testing::inspect_bank(disc_jp, &bank_name, &language, &why) && bank_name == "fox.ssm" &&
              language == "Japanese",
          "and the Japanese one too");
    check(!host::cosmetics::testing::inspect_bank(sound_bank(49, 516, us_stereo, 0), &bank_name, &language, &why),
          "a bank with one sound fewer is refused");
    check(!host::cosmetics::testing::inspect_bank(sound_bank(50, 516, {30}, 0), &bank_name, &language, &why) &&
              why.find("channel") != std::string::npos,
          "a sound with another channel count is refused, and the message says so");
    check(!host::cosmetics::testing::inspect_bank(sound_bank(50, 516, us_stereo, 0, 32, 0x0A), &bank_name, &language, &why) &&
              why.find("ADPCM") != std::string::npos,
          "a sound that is not ADPCM is refused");
    {
      // A skin's bank loads into a voice slot of its own, so the slot (640 KiB) is the size limit,
      // not the room the game keeps for fox.ssm (573,216 bytes). What the game is handed must put
      // every sound inside the slot.
      uint32_t stock_sounds = 99;
      const auto served_inside_slot = [&](const std::vector<uint8_t>& raw, const std::vector<uint8_t>& served) {
        const uint32_t table = read_be32(served.data()), room = read_be32(served.data() + 4);
        const size_t data = (0x10 + (size_t)table + 31) & ~(size_t)31;
        if (room % 32 || room > MU_VOICE_SAMPLE_BYTES || served.size() != data + room) return false;
        const size_t kept = std::min(raw.size(), served.size());
        return std::equal(served.begin() + 8, served.begin() + (std::ptrdiff_t)kept, raw.begin() + 8) &&
               std::all_of(served.begin() + (std::ptrdiff_t)kept, served.end(), [](uint8_t byte) { return byte == 0; });
      };
      const auto peer = [](const std::vector<uint8_t>& raw) {
        return host::cosmetics::peer_costume_voice(raw, "PlFxNr.dat", std::string(64, 'a'), false).bytes;
      };
      const auto large = sound_bank(50, 516, us_stereo, 0x5A, 12000);   // 624,000 bytes of samples
      const auto large_served = peer(large);
      check(host::cosmetics::testing::inspect_bank(large, &bank_name, &language, &why, &stock_sounds) &&
                bank_name == "fox.ssm" && stock_sounds == 0 && large_served && served_inside_slot(large, *large_served) &&
                read_be32(large_served->data() + 4) == 624000,
            "a bank larger than the game's own, inside a voice slot, is accepted whole");
      const auto huge = sound_bank(50, 516, us_stereo, 0x5A, 12640);    // 657,280 bytes: past the slot
      check(!host::cosmetics::testing::inspect_bank(huge, &bank_name, &language, &why) &&
                why.find("640 KB") != std::string::npos && !peer(huge),
            "a bank with more samples than a voice slot holds is refused, also from an opponent");

      // Some tools round the header's sample size up to a block and do not write the padding: the
      // file ends a few bytes early. A console reads that; the missing end is served as silence.
      auto unpadded = disc_us; unpadded.resize(unpadded.size() - 8);
      const auto unpadded_served = peer(unpadded);
      check(host::cosmetics::testing::inspect_bank(unpadded, &bank_name, &language, &why, &stock_sounds) &&
                stock_sounds == 0 && unpadded_served && unpadded_served->size() == disc_us.size() &&
                served_inside_slot(unpadded, *unpadded_served),
            "a bank whose file lacks the last block's padding is accepted, padded with silence");
      // A whole sound missing, or an address past the samples: that sound keeps the game's own.
      auto cut = disc_us; cut.resize(cut.size() - 40);
      const auto cut_served = peer(cut);
      check(host::cosmetics::testing::inspect_bank(cut, &bank_name, &language, &why, &stock_sounds) && stock_sounds == 1 &&
                cut_served && cut_served->size() == disc_us.size() - 32 && served_inside_slot(cut, *cut_served),
            "a bank cut short by a sound is accepted without that sound, and nothing past the file is served");
      auto outside = disc_us; be32(outside, 0x10 + 8 + 8, 0x00FFFFFF);   // the first sound's end address
      check(host::cosmetics::testing::inspect_bank(outside, &bank_name, &language, &why, &stock_sounds) && stock_sounds == 1,
            "a sound that points outside the sample data is counted as one the game keeps");
      auto wrapped = disc_us; be32(wrapped, 0x10 + 8 + 12, 0xFFFFFFF2);   // the first sound's start address
      check(host::cosmetics::testing::inspect_bank(wrapped, &bank_name, &language, &why, &stock_sounds) && stock_sounds == 1,
            "and so is one whose start address would wrap around");
      auto empty = disc_us; empty.resize((0x10 + read_be32(empty.data()) + 31) & ~31u);
      check(!host::cosmetics::testing::inspect_bank(empty, &bank_name, &language, &why), "a bank with no samples is refused");
      auto lying = disc_us; be32(lying, 4, 0xFFFFFFF0);
      check(!host::cosmetics::testing::inspect_bank(lying, &bank_name, &language, &why) && !peer(lying),
            "a header that names 4 GB of samples is refused");
    }

    // One zip per mod: the costume, the bank and a manifest with the mod's name.
    const auto wolf_costume = skeleton_dat(0x2 | 0x10, 5.0f, false, "PlyFox5KGr_Share_joint");   // looks only
    const auto wolf_bank = sound_bank(50, 516, us_stereo, 0xAA);
    fs::path wolf_zip = voice_folder / L"wolf.zip";
    write_file(wolf_zip, stored_zip({{"Wolf/PlFxGr.dat", wolf_costume}, {"Wolf/sound/wolf.ssm", wolf_bank},
                                     {"Wolf/mod.json", text_bytes("{\"name\": \"Wolf\"}")}}));
    auto wolf = host::cosmetics::import_file(wolf_zip.string());
    check(wolf.ok && listed(wolf.asset_id).name == "Wolf" && listed(wolf.asset_id).voice == "fox.ssm" &&
              listed(wolf.asset_id).target_path == "PlFxGr.dat" && listed(wolf.asset_id).selected,
          "a zip with a costume and a bank imports one skin that carries the voice");
    check(read_file(voice_folder / L"CosmeticMods" / L"assets" / fs::u8path(wolf.asset_id) / L"companions" / L"voice.ssm") == wolf_bank,
          "the bank is stored beside the skin's pictures");

    // A bank that does not keep the game's sounds: the whole zip is refused, the costume too.
    fs::path short_zip = voice_folder / L"short.zip";
    write_file(short_zip, stored_zip({{"PlFxNr.dat", skeleton_dat(0x2 | 0x10, 5.0f, false)},
                                      {"fox.ssm", sound_bank(49, 516, us_stereo, 0xCC)}}));
    auto refused = host::cosmetics::import_file(short_zip.string());
    check(!refused.ok && refused.message.find("49 sounds") != std::string::npos &&
              refused.message.find("50 from id 516") != std::string::npos && host::cosmetics::assets().size() == 1,
          "a bank with a different sound count is refused with both counts, and nothing of the zip is imported");
    fs::path falco_zip = voice_folder / L"falco.zip";
    write_file(falco_zip, stored_zip({{"PlFxNr.dat", skeleton_dat(0x2 | 0x10, 5.0f, false)},
                                      {"voice.ssm", sound_bank(53, 463, {2, 33, 34}, 0xCC)}}));
    refused = host::cosmetics::import_file(falco_zip.string());
    check(!refused.ok && refused.message.find("Falco") != std::string::npos && host::cosmetics::assets().size() == 1,
          "another fighter's bank is refused for this skin");

    // A second skin, for the default costume, with a bone hung elsewhere in the tree (off online);
    // then a bank on its own.
    fs::path kitsune_path = voice_folder / L"kitsune.dat";
    write_file(kitsune_path, skeleton_dat(0x2, 5.0f, false, "PlyFox5K_Share_joint", false, true));
    auto kitsune = host::cosmetics::import_file(kitsune_path.string());
    const auto kitsune_bank = sound_bank(50, 516, us_stereo, 0xBB, 64);   // longer than the disc's bank
    fs::path loose_bank = voice_folder / L"fox.ssm";
    write_file(loose_bank, kitsune_bank);
    auto loose = host::cosmetics::import_file(loose_bank.string());
    check(kitsune.ok && !loose.ok && loose.message.find("2 skins") != std::string::npos,
          "a bank alone is refused with advice when two skins could take it");
    fs::path named_bank = voice_folder / L"Fox Default.ssm";
    write_file(named_bank, kitsune_bank);
    loose = host::cosmetics::import_file(named_bank.string());
    check(loose.ok && loose.asset_id == kitsune.asset_id && listed(kitsune.asset_id).voice == "fox.ssm" &&
              listed(kitsune.asset_id).voice_source == "Fox Default.ssm",
          "a bank named after a costume becomes the voice of that costume's skin");
    check(host::cosmetics::import_voice(named_bank.string(), kitsune.asset_id).already_present,
          "giving a skin the same bank again changes nothing");
    check(!host::cosmetics::import_voice(named_bank.string(), "no-such-skin").ok, "a bank needs an installed skin");

    // The catalog on disk keeps the voices.
    host::cosmetics::configure((voice_folder / L"port-settings.ini").string());
    check(listed(wolf.asset_id).voice == "fox.ssm" && listed(kitsune.asset_id).voice == "fox.ssm" &&
              listed(wolf.asset_id).selected && listed(kitsune.asset_id).selected,
          "the voices are still there after the catalog is loaded again");

    // The game starts. The English bank file has two candidate voices; the Japanese one fits none.
    auto fst = audio_fst("fox.ssm", jp_at, (uint32_t)disc_jp.size(), us_at, (uint32_t)disc_us.size(),
                         {{"PlFxGr.dat", green_at, (uint32_t)green_retail.size()},
                          {"PlFxNr.dat", default_at, (uint32_t)default_retail.size()}});
    host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
    uint8_t probe[4];
    check(read_be32(fst.data() + 56) == disc_us.size() && read_be32(fst.data() + 32) == disc_jp.size() &&
              host::cosmetics::read(us_at, 0, probe, 4) == OverrideRead::NotOverridden &&
              host::cosmetics::read(jp_at, 0, probe, 4) == OverrideRead::NotOverridden,
          "costume banks leave the stock files and both FST lengths intact");
    auto skin_voice = [](uint32_t at) {
      return host::cosmetics::costume_voice(host::cosmetics::applied_asset(at), false);
    };
    const auto green_voice = skin_voice(green_at);
    const auto default_voice = skin_voice(default_at);
    check(green_voice.bank == 11 && green_voice.bytes && *green_voice.bytes == wolf_bank &&
              default_voice.bank == 11 && default_voice.bytes && *default_voice.bytes == kitsune_bank,
          "the two costumes resolve independent banks for the same stock SEM bank");
    check(!host::cosmetics::costume_voice(wolf.asset_id, true).bytes,
          "the English bank falls back to stock in Japanese");
    check(host::cosmetics::select_variant_live("PlFxGr.dat", "", &error) &&
              host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxGr.dat").ok &&
              !skin_voice(green_at).bytes && skin_voice(default_at).bytes == default_voice.bytes,
          "selecting stock leaves only the other costume's bank");
    check(host::cosmetics::select_variant_live("PlFxGr.dat", wolf.asset_id, &error) &&
              host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxGr.dat").ok &&
              skin_voice(green_at).bytes == green_voice.bytes,
          "reselecting the costume restores its own bank");

    // Several costumes of one fighter in one mod, and a voice for a costume named by the manifest.
    fs::path pair_zip = voice_folder / L"star.zip";
    write_file(pair_zip, stored_zip({{"PlFxOr.dat", costume_dat("PlyFox5KOr")}, {"PlFxLa.dat", costume_dat("PlyFox5KLa")},
                                     {"star.ssm", wolf_bank}, {"mod.json", text_bytes("{\"name\":\"Star\"}")},
                                     {"PlFxOr csp.png", png(136, 188)}}));
    auto pair = host::cosmetics::import_file(pair_zip.string());
    size_t star_voices = 0, star_pictures = 0;
    for (const auto& item : host::cosmetics::assets()) {
      if (item.name != "Star, Orange" && item.name != "Star, Lavender") continue;
      star_voices += item.voice == "fox.ssm";
      star_pictures += !item.preview_path.empty();
    }
    check(pair.ok && star_voices == 2 && star_pictures == 1,
          "a zip with two costumes of one fighter gives both the voice, and each the picture named for it");
    std::string orange_id;
    for (const auto& item : host::cosmetics::assets()) if (item.name == "Star, Orange") orange_id = item.id;
    check(host::cosmetics::remove_voice(orange_id, &error) && listed(orange_id).voice.empty(), "a voice can be taken away again");
    fs::path voice_zip = voice_folder / L"voice only.zip";
    write_file(voice_zip, stored_zip({{"sounds/new.ssm", kitsune_bank},
                                      {"mod.json", text_bytes("{\"slot\": \"Fox Orange\"}")}}));
    auto voice_only = host::cosmetics::import_file(voice_zip.string());
    check(voice_only.ok && voice_only.asset_id == orange_id && listed(orange_id).voice == "fox.ssm",
          "a zip with only a bank goes to the skin of the costume its manifest names");
    fs::path two_zip = voice_folder / L"two banks.zip";
    write_file(two_zip, stored_zip({{"a.ssm", wolf_bank}, {"b.ssm", kitsune_bank}}));
    check(!host::cosmetics::import_file(two_zip.string()).ok, "a zip with two banks and no manifest is refused");

    // The applied snapshot is this launch's: the voices added since wait for a restart.
    check(host::cosmetics::pending_restart(), "a voice added while the game runs waits for a restart");
    g_disc_table.clear(); g_disc_bytes.clear();
  }

  // A picture given to one skin afterwards: the skin's own shows, the costume's added one fills in
  // where a skin has none.
  {
    using host::cosmetics::PortraitSource;
    host::cosmetics::thaw_after_online_session();
    host::cosmetics::set_online_probe(nullptr);
    fs::path own_folder = folder / L"skin-pictures";
    fs::create_directories(own_folder, ec);
    host::cosmetics::configure((own_folder / L"port-settings.ini").string());
    const auto retail_default = skeleton_dat(0x2, 5.0f, false);
    const auto other_model = skeleton_dat(0x2 | 0x10, 5.0f, false);
    const auto imported = skeleton_dat(0x2, 5.5f, false);
    constexpr uint32_t retail_default_at = 0x100;
    g_disc_bytes.assign(0x400, 0);
    std::copy(retail_default.begin(), retail_default.end(), g_disc_bytes.begin() + retail_default_at);
    g_disc_table = {{"PlFxNr.dat", {retail_default_at, (uint32_t)retail_default.size()}}};
    fs::path pack_folder = own_folder / L"pack";
    fs::create_directories(pack_folder, ec);
    write_file(pack_folder / L"PlFxNr.dat", other_model);
    const auto extra_skin = host::cosmetics::import_file((pack_folder / L"PlFxNr.dat").string());
    fs::path import_path = own_folder / L"mine.dat";
    write_file(import_path, imported);
    auto mine = host::cosmetics::import_file(import_path.string());
    const auto& other_skin_id = extra_skin.asset_id;
    check(extra_skin.ok && mine.ok, "the slot has two installed skins");
    bool import_named = false;
    for (const auto& item : host::cosmetics::assets()) import_named |= item.id == mine.asset_id && item.source_name == "mine.dat";
    check(import_named, "an import's listing names the file it came from");

    auto csp_path_of = [](const std::string& slot) {
      std::string path; size_t count = 0;
      for (const auto& item : host::cosmetics::active_companions())
        if (item.kind == "csp" && item.target_path == slot) { path = item.path; ++count; }
      return count == 1 ? path : std::string();
    };
    auto fst = one_file_fst(retail_default_at, (uint32_t)retail_default.size(), "PlFxNr.dat");
    auto apply = [&] { host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size()); };

    // From a PNG.
    fs::path first_png = own_folder / L"first.png", bad_png = own_folder / L"bad.png";
    write_file(first_png, png(136, 188));
    write_file(bad_png, {1, 2, 3, 4});
    check(host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Standard,
          "a skin with no picture and no added one shows the standard picture");
    check(!host::cosmetics::set_skin_portrait(mine.asset_id, bad_png.string(), "csp").ok &&
              !host::cosmetics::set_skin_portrait("no-such-skin", first_png.string(), "csp").ok &&
              !host::cosmetics::set_skin_portrait(mine.asset_id, first_png.string(), "banner").ok,
          "a file that is no PNG, an unknown skin and an unknown kind are refused");
    auto set = host::cosmetics::set_skin_portrait(mine.asset_id, first_png.string(), "csp");
    check(set.ok && set.asset_id == mine.asset_id && host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Own,
          "a PNG becomes the skin's own portrait");
    // The costume's added picture, and one for another costume and another fighter.
    fs::path slot_png = own_folder / L"slot.png";
    write_file(slot_png, png(136, 189));
    check(host::cosmetics::import_portrait(slot_png.string(), "PlFxNr.dat", "csp").ok &&
              host::cosmetics::import_portrait(slot_png.string(), "PlFxGr.dat", "csp").ok &&
              host::cosmetics::import_portrait(slot_png.string(), "PlCaNr.dat", "csp").ok,
          "costumes get added pictures");
    check(host::cosmetics::skin_portrait_source(other_skin_id, "csp") == PortraitSource::Costume &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Own &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "stock") == PortraitSource::Standard,
          "the list says which picture each skin shows");
    check(host::cosmetics::select_variant("PlFxNr.dat", mine.asset_id, &error), "the import is selected");
    apply();
    check(csp_path_of("PlFxNr.dat").find(mine.asset_id) != std::string::npos,
          "the selected skin's own portrait is the one shown");
    // Another skin of the same slot, with none of its own: the costume's added picture, also live.
    check(host::cosmetics::select_variant_live("PlFxNr.dat", other_skin_id, &error) &&
              host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxNr.dat").ok &&
              csp_path_of("PlFxNr.dat").find("portrait-PlFxNr") != std::string::npos,
          "a skin without its own portrait shows the costume's added one");
    check(host::cosmetics::select_variant_live("PlFxNr.dat", mine.asset_id, &error) &&
              host::cosmetics::republish_slot(fst.data(), (uint32_t)fst.size(), "PlFxNr.dat").ok &&
              csp_path_of("PlFxNr.dat").find(mine.asset_id) != std::string::npos,
          "stepping back to the skin with its own portrait shows that one again");

    // Copy a portrait to the other installed skin.
    auto choices = host::cosmetics::portrait_choices(other_skin_id, "csp");
    bool offers_import = false, offers_slot = false, offers_green = false, offers_other = false;
    for (const auto& choice : choices) {
      offers_import |= choice.asset_id == mine.asset_id && !choice.label.empty();
      offers_slot |= choice.asset_id == "portrait-PlFxNr";
      offers_green |= choice.asset_id == "portrait-PlFxGr";
      offers_other |= choice.asset_id == "portrait-PlCaNr" || choice.asset_id == other_skin_id;
    }
    check(choices.size() == 3 && offers_import && offers_slot && offers_green && !offers_other,
          "the choices are the fighter's other entries that have a portrait");
    check(host::cosmetics::portrait_choices(other_skin_id, "stock").empty(), "no entry has a stock icon to offer");
    check(!host::cosmetics::set_skin_portrait_from(other_skin_id, "portrait-PlCaNr", "csp", &error) &&
              !host::cosmetics::set_skin_portrait_from(other_skin_id, mine.asset_id, "stock", &error),
          "another fighter's picture, or a picture the source does not have, is refused");
    check(host::cosmetics::set_skin_portrait_from(other_skin_id, mine.asset_id, "csp", &error) &&
              host::cosmetics::skin_portrait_source(other_skin_id, "csp") == PortraitSource::Own,
          "an installed skin takes a copy of another skin's portrait");
    check(host::cosmetics::select_variant("PlFxNr.dat", other_skin_id, &error), "the other skin is selected");
    apply();
    const std::string other_picture = csp_path_of("PlFxNr.dat");
    check(other_picture.find(other_skin_id) != std::string::npos && read_file(fs::path(other_picture)) == png(136, 188),
          "the other skin shows its copy, kept in the catalog");

    // Taken away from the source: the copy stays, and the source falls back to the costume's picture.
    check(host::cosmetics::clear_skin_portrait(mine.asset_id, "csp", &error) &&
              !host::cosmetics::clear_skin_portrait(mine.asset_id, "csp", &error) &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Costume,
          "a skin's own portrait can be removed, once");
    apply();
    check(csp_path_of("PlFxNr.dat") == other_picture && read_file(fs::path(other_picture)) == png(136, 188),
          "removing the source's picture leaves the copy in place");
    check(host::cosmetics::select_variant("PlFxNr.dat", mine.asset_id, &error), "the import is selected again");
    apply();
    check(csp_path_of("PlFxNr.dat").find("portrait-PlFxNr") != std::string::npos,
          "the skin whose portrait was removed shows the costume's added one");
    // A stock icon, replaced by another: one picture of the kind stays.
    fs::path stock_png = own_folder / L"stock.png", stock_two = own_folder / L"stock two.png";
    write_file(stock_png, png(24, 24));
    write_file(stock_two, png(24, 25));
    check(host::cosmetics::set_skin_portrait(mine.asset_id, stock_png.string(), "stock").ok &&
              host::cosmetics::set_skin_portrait(mine.asset_id, stock_two.string(), "stock").ok,
          "a stock icon is set and replaced");
    apply();
    size_t stocks = 0, new_stocks = 0;
    for (const auto& item : host::cosmetics::active_companions())
      if (item.kind == "stock" && item.target_path == "PlFxNr.dat") {
        ++stocks; new_stocks += read_file(fs::path(item.path)) == png(24, 25);
      }
    check(stocks == 1 && new_stocks == 1, "the replaced stock icon is the one shown");

    // The catalog is read again, and the pack is scanned again: the pictures stay with their skins.
    host::cosmetics::configure((own_folder / L"port-settings.ini").string());
    check(host::cosmetics::skin_portrait_source(other_skin_id, "csp") == PortraitSource::Own &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "stock") == PortraitSource::Own &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Costume,
          "the skins' own pictures are there after the catalog is read again");
    check(host::cosmetics::select_variant("PlFxNr.dat", other_skin_id, &error), "the second skin can still be selected");
    apply();
    check(csp_path_of("PlFxNr.dat") == other_picture, "and it is still the one shown");

    // A costume's picture entry given to a skin of that costume switches itself off, so the standard
    // costume shows the game's picture again; another costume's entry stays on.
    check(host::cosmetics::set_skin_portrait_from(mine.asset_id, "portrait-PlFxGr", "csp", &error) &&
              host::cosmetics::clear_skin_portrait(mine.asset_id, "csp", &error) &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Costume,
          "taking another costume's picture leaves this costume's entry on");
    check(host::cosmetics::set_skin_portrait_from(mine.asset_id, "portrait-PlFxNr", "csp", &error) &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Own &&
              host::cosmetics::clear_skin_portrait(mine.asset_id, "csp", &error) &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Standard,
          "a skin that takes its costume's picture entry turns that entry off");
    const auto model_hash = host::cosmetics::cosmetic_internal::sha256(imported);
    const auto install = host::cosmetics::portrait_install(mine.asset_id, model_hash);
    check(install.first && host::cosmetics::remove_asset(mine.asset_id, &error) &&
              host::cosmetics::import_file(import_path.string()).asset_id == mine.asset_id,
          "reinstalling the same model keeps its catalog ID");
    const auto reinstalled = host::cosmetics::portrait_install(mine.asset_id, model_hash);
    check(reinstalled.first && reinstalled != install &&
              host::cosmetics::retake_skin_portrait(mine.asset_id, model_hash, install, png(136, 188), "").empty() &&
              host::cosmetics::skin_portrait_source(mine.asset_id, "csp") == PortraitSource::Standard,
          "a pending retake cannot write into a replacement install with the same model");
    const auto retaken = host::cosmetics::retake_skin_portrait(mine.asset_id, model_hash, reinstalled, png(136, 188), "Dash");
    host::cosmetics::configure((own_folder / L"port-settings.ini").string());
    bool retake_reloaded = false;
    for (const auto& item : host::cosmetics::assets())
      retake_reloaded |= item.id == mine.asset_id && item.retaken_portrait && item.csp_path == retaken;
    check(!retaken.empty() && retake_reloaded, "the persisted retake takes precedence in Manage after a restart");
    g_disc_table.clear(); g_disc_bytes.clear();
  }

  // The catalog writes companion portraits with extended paths. Walk those paths on cleanup too.
  const auto& path = folder.native();
  if (path.compare(0, 4, L"\\\\?\\") != 0 && path.compare(0, 4, L"\\\\.\\") != 0)
    folder = path.compare(0, 2, L"\\\\") == 0 ? L"\\\\?\\UNC\\" + path.substr(2) : L"\\\\?\\" + path;
  fs::remove_all(folder, ec);
  check(!ec, "remove temporary catalog");
  if (failures) std::fprintf(stderr, "%d cosmetic mod test(s) failed\n", failures);
  else std::puts("cosmetic mod tests passed");
  return failures ? 1 : 0;
}
