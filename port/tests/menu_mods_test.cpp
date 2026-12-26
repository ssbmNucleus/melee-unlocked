// Menu mods (port/mods/menu_archives.h): the checks a menu file passes before it is installed and served, the
// DAT Texture Wizard layout made readable, and the store's install, replace, serve and remove. Offline,
// no disc: the "retail" file is built here.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "../mods/menu_archives.h"
#include "../runtime/host/http_client.h"
#include "../runtime/host/vcdiff.h"

namespace fs = std::filesystem;
namespace mm = host::menu_mods;

static int g_failures = 0;
static void check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

static void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  b[at] = (uint8_t)(v >> 24); b[at + 1] = (uint8_t)(v >> 16); b[at + 2] = (uint8_t)(v >> 8); b[at + 3] = (uint8_t)v;
}

static uint32_t get32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}

struct MenuDat {
  std::vector<uint8_t> data;
  std::map<uint32_t, uint32_t> pointers;
  std::vector<std::pair<std::string, uint32_t>> roots;

  explicit MenuDat(size_t size) : data(size) {}

  std::vector<uint8_t> file() const {
    std::vector<uint8_t> b(32 + data.size() + pointers.size() * 4 + roots.size() * 8);
    put32(b, 4, uint32_t(data.size()));
    put32(b, 8, uint32_t(pointers.size()));
    put32(b, 12, uint32_t(roots.size()));
    std::copy(data.begin(), data.end(), b.begin() + 32);
    size_t at = 32 + data.size();
    for (const auto& [field, target] : pointers) {
      put32(b, 32 + field, target);
      put32(b, at, field);
      at += 4;
    }
    const size_t strings = b.size();
    for (const auto& [name, offset] : roots) {
      put32(b, at, offset);
      put32(b, at + 4, uint32_t(b.size() - strings));
      b.insert(b.end(), name.begin(), name.end());
      b.push_back(0);
      at += 8;
    }
    put32(b, 0, uint32_t(b.size()));
    return b;
  }
};

static std::vector<uint8_t> background_archive(uint8_t scene, uint8_t controls, bool stage) {
  MenuDat dat(0x600);
  const std::string root = stage ? "MnSelectStageDataTable" : "MnSelectChrDataTable";
  dat.roots.emplace_back(root, 0);
  for (uint32_t i = 0; i < 9; ++i) {
    // Eight scene descriptors (including shape animation), then the untouched hand model.
    const uint32_t value = 0x100 + i * 0x80;
    const uint32_t field = stage && i >= 4 && i < 8 ? 0xb0 + 4 * (i - 4) : 4 * i;
    dat.pointers[field] = value;
    // The last byte of a descriptor's extent is padding, but does survive the transplant.
    dat.data[value + 0x60] = i == 8 ? controls : uint8_t(scene + i);
  }
  dat.data[0x107] = 1;  // perspective camera
  return dat.file();
}

static MenuDat main_menu(uint8_t backdrop, uint8_t lettering, uint8_t rules = 0, uint8_t name_entry = 0) {
  MenuDat dat(0x300);
  dat.roots = {{"MenMainBack_Top_joint", 0}, {"MenMainPanel_Top_matanim_joint", 0x40},
               {"MenMainConRl_Top_joint", 0x80}, {"MenMainConEtNw_Top_joint", 0xc0}};
  dat.pointers[12] = 0x200;
  dat.pointers[0x20c] = 0x240;
  dat.pointers[0x24c] = 0x280;
  dat.data[0x294] = backdrop;  // background art joint 3
  dat.data[0x4c] = lettering;
  dat.data[0x94] = rules;
  dat.data[0xd4] = name_entry;
  return dat;
}

static std::vector<uint8_t> insert_relocation(std::vector<uint8_t> bytes, uint32_t field) {
  const size_t at = 32 + get32(bytes, 4);
  bytes.insert(bytes.begin() + at, 4, 0);
  put32(bytes, at, field);
  put32(bytes, 0, uint32_t(bytes.size()));
  put32(bytes, 8, get32(bytes, 8) + 1);
  return bytes;
}

static std::vector<uint8_t> duplicate_relocation(const std::vector<uint8_t>& bytes) {
  return insert_relocation(bytes, get32(bytes, 32 + get32(bytes, 4)));
}

static void labels(MenuDat& dat, uint32_t root, uint32_t joint, uint32_t frames, uint8_t tone) {
  const uint32_t base = uint32_t(dat.data.size());
  const uint32_t mat = base + joint * 12, tex = mat + 0x10, anim = tex + 0x18, track = anim + 0x10;
  const uint32_t table = track + 0x18, image = table + frames * 4, pixels = image + 0x18;
  dat.data.resize(pixels + 32);
  for (uint32_t i = 0, at = root; i < joint; ++i) {
    dat.pointers[at + 4] = base + i * 12;
    at = base + i * 12;
  }
  dat.pointers[base + (joint - 1) * 12 + 8] = mat;
  dat.pointers[mat + 8] = tex;
  dat.pointers[tex + 8] = anim;
  dat.pointers[tex + 12] = table;
  put32(dat.data, tex + 20, frames << 16);
  dat.pointers[anim + 8] = track;
  dat.data[track + 12] = 1;  // image-index track
  dat.pointers[track + 16] = track + 20;
  put32(dat.data, track + 4, 1);
  dat.data[track + 20] = 0;
  for (uint32_t i = 0; i < frames; ++i) dat.pointers[table + i * 4] = image;
  dat.pointers[image] = pixels;
  put32(dat.data, image + 4, 8u << 16 | 8u);
  dat.data[pixels] = tone;
}

static uint8_t label_tone(const std::vector<uint8_t>& file, unsigned root, unsigned joint, unsigned frame) {
  const size_t roots = 32 + get32(file, 4) + get32(file, 8) * 4;
  auto ptr = [&](uint32_t field) { return get32(file, 32 + field); };
  uint32_t at = get32(file, roots + root * 8);
  for (unsigned i = 0; i < joint; ++i) at = ptr(at + 4);
  const uint32_t tex = ptr(ptr(at + 8) + 8);
  const uint32_t images = ptr(tex + 12);
  return file.at(32 + ptr(ptr(images + frame * 4)));
}

// An HSD archive: `data_words` words of data, a pointer at data offset 0 to `target`, one root symbol
// `root` at 0, then `tail` bytes after the tables (where DAT Texture Wizard puts a grown texture).
static std::vector<uint8_t> archive(const char* root, uint32_t data_words, uint32_t target, uint32_t tail = 0,
                                    uint8_t fill = 0x11, const char* reference = nullptr) {
  const uint32_t data = data_words * 4, relocs = 1, roots = 1;
  std::string names = std::string(root) + '\0';
  const size_t reference_name = names.size();
  if (reference) names += std::string(reference) + '\0';
  const uint32_t strings_at = 0x20 + data + relocs * 4 + (roots + (reference != nullptr)) * 8;
  const uint32_t size = strings_at + (uint32_t)names.size() + tail;
  std::vector<uint8_t> b(size, 0);
  put32(b, 0, size);
  put32(b, 4, data);
  put32(b, 8, relocs);
  put32(b, 12, roots);
  put32(b, 16, reference != nullptr);
  for (uint32_t i = 4; i < data; ++i) b[0x20 + i] = fill;
  put32(b, 0x20, target);                // the data's first word: a pointer
  put32(b, 0x20 + data, 0);              // relocation: data offset 0
  put32(b, 0x20 + data + 4, 0);          // root at 0
  put32(b, 0x20 + data + 8, 0);          // its name at 0 of the strings
  if (reference) put32(b, strings_at - 4, (uint32_t)reference_name);
  std::memcpy(&b[strings_at], names.data(), names.size());
  for (uint32_t i = 0; i < tail; ++i) b[strings_at + names.size() + i] = 0xAB;
  return b;
}

static std::vector<uint8_t> read_fixture(const char* path) {
  std::ifstream file(fs::u8path(path), std::ios::binary);
  return {std::istreambuf_iterator<char>(file), {}};
}

static bool write_fixture(const fs::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream file(path, std::ios::binary);
  return bool(file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

// Export the same part bytes the Gallery saves for these disc-derived posts,
// or apply a Slippi patch in isolation to check what a clean profile loaded.
static int export_fixture(char** args) {
  const auto base = read_fixture(args[1]);
  const auto custom = read_fixture(args[2]);
  if (std::strcmp(args[0], "--patch") == 0) {
    std::vector<uint8_t> result;
    return host::vcdiff_decode(base.data(), base.size(), custom.data(), custom.size(), result) &&
           write_fixture(fs::u8path(args[3]), result) ? 0 : 1;
  }
  std::string why;
  const auto parts = mm::extract_parts(args[0], custom, base, &why);
  if (parts.empty()) {
    std::fprintf(stderr, "fixture did not supply art: %s\n", why.c_str());
    return 1;
  }
  for (const auto& part : parts)
    if (!write_fixture(fs::u8path(args[3]) / mm::part_key(part.kind), part.bytes)) return 1;
  return 0;
}

int main(int argc, char** argv) {
  if (argc != 1) return argc == 5 ? export_fixture(argv + 1) : 2;
  const std::vector<uint8_t> retail = archive("MnSelectChrDataTable", 64, 16);
  std::string why;

  // Names.
  check(mm::target_of("Vaporwave CSS 1.1/MnSlChr.dat") == "MnSlChr.usd", "a CSS file's target");
  check(mm::target_of("MnSlChr.usd - Blue Space CSS (v2 by NyxTheShield).dat") == "MnSlChr.usd", "a decorated CSS name");
  check(mm::target_of("Blue MnSlMap.dat").empty(), "a stage select is not taken yet");
  check(mm::target_of("PlFxNr.dat").empty(), "a costume is no menu");
  check(mm::target_of("MnSlChr.png").empty(), "a picture is no menu");
  check(mm::kind_of("GmPause.dat") == "Pause screen", "pause kind");
  check(mm::kind_of("IfAll.dat") == "HUD font", "HUD kind");
  check(!mm::unsupported_reason("IfAll.dat").empty(), "a HUD font says why");
  check(mm::unsupported_reason("MnSlChr.dat").empty(), "a CSS is offered");

  // The checks.
  check(mm::check("MnSlChr.usd", retail, retail, &why), "the retail file passes");
  check(mm::check("MnSlChr.usd", archive("MnSelectChrDataTable", 80, 64, 0, 0x22), retail, &why),
        "another layout with the same symbols passes");
  check(!mm::check("MnSlMap.usd", retail, retail, &why), "a file this game does not take");
  check(!mm::check("MnSlChr.usd", archive("MnSelectStageDataTable", 64, 16), retail, &why), "another screen's symbols");
  check(!mm::check("MnSlChr.usd", archive("MnSelectChrDataTable", 64, 999), retail, &why), "a pointer past the data");
  {
    const auto with_ref = archive("MnSelectChrDataTable", 64, 16, 0, 0x11, "shared_texture");
    check(mm::check("MnSlChr.usd", with_ref, with_ref, &why), "matching external symbol");
    check(!mm::check("MnSlChr.usd", with_ref, retail, &why), "extra external symbol");
    check(!mm::check("MnSlChr.usd", archive("MnSelectChrDataTable", 64, 16, 0, 0x11, "other_texture"),
                     with_ref, &why), "different external symbol with the same root");
    auto limit = retail;
    limit.resize(mm::kMaxBytes);
    check(mm::check("MnSlChr.usd", limit, retail, &why), "8 MiB is inclusive");
    limit.push_back(0);
    check(!mm::check("MnSlChr.usd", limit, retail, &why), "one byte beyond 8 MiB");
    auto too_much_growth = archive("MnSelectChrDataTable", 64, 320,
                                   (uint32_t)(mm::kMaxBytes - retail.size()));
    const auto original = too_much_growth;
    check(!mm::normalize(&too_much_growth) && too_much_growth == original, "normalization cannot grow past 8 MiB");
  }
  {
    auto b = retail;
    put32(b, 0, (uint32_t)b.size() + 4);
    check(!mm::check("MnSlChr.usd", b, retail, &why), "a header larger than the file");
    b = retail;
    put32(b, 8, 0x01000000);
    check(!mm::check("MnSlChr.usd", b, retail, &why), "a relocation table past the end");
    b = retail;
    put32(b, 0x20 + 256, 4096);
    check(!mm::check("MnSlChr.usd", b, retail, &why), "a relocation outside the data");
    b = retail;
    put32(b, 0x20 + 256 + 8, 4096);
    check(!mm::check("MnSlChr.usd", b, retail, &why), "a symbol name outside the strings");
    b.resize(10);
    check(!mm::check("MnSlChr.usd", b, retail, &why), "a short file");
    check(!mm::check("MnSlChr.usd", std::vector<uint8_t>(mm::kMaxBytes + 1, 0), retail, &why), "an oversized file");
    check(!mm::check("MnSlChr.usd", retail, {}, &why), "no retail copy to compare");
  }

  // A texture after the tables (DAT Texture Wizard): refused as it is, read after normalize.
  {
    // The names end at data offset 256 + 4 + 8 + 21 = 289; the picture after them, 32-byte aligned, at 320.
    const uint32_t data = 64 * 4, names_end = data + 4 + 8 + (uint32_t)sizeof("MnSelectChrDataTable");
    const uint32_t tail_at = (names_end + 31) & ~31u;
    auto grown = archive("MnSelectChrDataTable", 64, tail_at, 96);
    check(!mm::check("MnSlChr.usd", grown, retail, &why), "a pointer to after the tables is refused as it is");
    // Loose is still not anywhere: into the tables, unaligned, or past the file.
    for (const uint32_t bad_to : {data + 2u, data + 8u, names_end, tail_at + 4u, names_end + 96u + 64u}) {
      auto bad = archive("MnSelectChrDataTable", 64, bad_to, 96);
      check(!mm::normalize(&bad) && !mm::check("MnSlChr.usd", bad, retail, &why),
            ("a pointer to data offset " + std::to_string(bad_to) + " is refused even loose").c_str());
    }
    auto fixed = grown;
    check(mm::normalize(&fixed), "normalize takes it");
    check(mm::check("MnSlChr.usd", fixed, retail, &why), "normalized, it passes");
    // The same bytes at the same offset of the data.
    check(fixed.size() > grown.size() && std::memcmp(fixed.data() + 0x20, grown.data() + 0x20, grown.size() - 0x20) == 0,
          "the data keeps every offset");
    auto junk = std::vector<uint8_t>(64, 0x55);
    check(!mm::normalize(&junk), "junk is no archive");
    auto plain = retail;
    check(mm::normalize(&plain) && plain == retail, "a readable file is left as it is");
  }

  // The store.
  for (const bool stage : {false, true}) {
    const std::string target = stage ? "MnSlMap.usd" : "MnSlChr.usd";
    const auto base = background_archive(10, 25, stage);
    const auto mod = background_archive(50, 99, stage);
    const auto default_art = background_archive(10, 99, stage);
    check(mm::extract_parts(target, default_art, base, &why).empty(), "a change outside the background is not offered");
    const auto parts = mm::extract_parts(target, mod, base, &why);
    auto applied = base;
    check(parts.size() == 1 && parts[0].kind == (stage ? mm::PartKind::StageBackground : mm::PartKind::Background),
          "the scene is one Background part");
    if (parts.size() == 1 && mm::apply_part(parts[0], &applied)) {
      for (size_t i = 0; i < 8; ++i) {
        const size_t field = stage && i >= 4 ? 0xb0 + 4 * (i - 4) : 4 * i;
        check(applied.at(32 + get32(applied, 32 + field) + 0x60) == 50 + i, "each display descriptor comes from the part");
      }
      check(applied.at(32 + get32(applied, 32 + 0x20) + 0x60) == 25, "the base keeps the other menu model");
      check(mm::check_screen(target, applied, base, &why), "the composed scene is a readable menu archive");
      auto corrupt = parts.front();
      const size_t roots = 32 + get32(corrupt.bytes, 4) + get32(corrupt.bytes, 8) * 4;
      const uint32_t joint = get32(corrupt.bytes, roots);
      corrupt.bytes = insert_relocation(std::move(corrupt.bytes), joint + 8);
      put32(corrupt.bytes, 32 + joint + 8, joint);
      const auto before = applied;
      check(!mm::apply_part(corrupt, &applied) && applied == before,
            "a saved cyclic background is refused without replacing the active scene");
    } else {
      check(false, "apply the extracted scene");
    }
  }
  {
    const std::string target = "MnMaAll.usd";
    const auto retail_main = main_menu(10, 20).file();
    auto with_child = main_menu(30, 40);
    with_child.pointers[8] = 0x100;
    const auto duplicate = duplicate_relocation(with_child.file());
    check(mm::extract_parts(target, duplicate, retail_main, &why).empty(),
          "a main-menu download that relocates a word twice cannot be installed");
    const auto mod = main_menu(30, 40, 41, 42).file();
    const auto lettering_only = main_menu(10, 40).file();
    auto patched = main_menu(10, 50).file();
    check(mm::extract_parts(target, lettering_only, retail_main, &why).empty(), "a lettering-only pack has no installable art");
    const auto parts = mm::extract_parts(target, mod, retail_main, &why);
    check(parts.size() == 1 && parts.front().kind == mm::PartKind::MainMenu, "the changed main menu is offered");
    if (parts.size() == 1 && mm::apply_part(parts.front(), &patched)) {
      const size_t roots = 32 + get32(patched, 4) + get32(patched, 8) * 4;
      auto joint = get32(patched, roots);
      for (int i = 0; i < 3; ++i) joint = get32(patched, 32 + joint + 12);
      check(patched.at(32 + joint + 0x14) == 30, "the main menu uses the new backdrop art");
      check(patched.at(32 + get32(patched, roots + 8) + 0xc) == 50, "the active menu supplies the visible lettering");
      check(patched.at(32 + get32(patched, roots + 16) + 0x14) == 0, "Rules keeps its active content");
      check(patched.at(32 + get32(patched, roots + 24) + 0x14) == 0, "Name Entry keeps its active content");
    } else {
      check(false, "apply the main-menu part");
    }
    const auto refused = [&](const std::vector<uint8_t>& bytes) {
      auto base = retail_main;
      return !mm::apply_part({mm::PartKind::MainMenu, bytes}, &base, &why) && base == retail_main;
    };
    check(refused(duplicate), "a duplicate relocation cannot replace the active archive");
    auto bad = with_child;
    bad.pointers[8] = 0;
    check(refused(bad.file()), "a cyclic joint tree is refused before publication");
    bad.pointers[8] = uint32_t(bad.data.size());
    check(refused(bad.file()), "a followed pointer at the end of the data block is refused");
    bad.pointers.erase(8);
    put32(bad.data, 8, 0xdeadbeef);
    check(refused(bad.file()), "an unrelocated nonzero joint pointer is refused");
    bad.roots.pop_back();
    check(refused(bad.file()), "a missing Name Entry root is refused");
    for (const auto& [field, count] : {std::pair{8u, 130u}, std::pair{12u, 1026u}}) {
      bad = with_child;
      bad.pointers.clear();
      bad.data.resize(0x200 + 0x40 * count);
      bad.pointers[field] = 0x200;
      for (uint32_t i = 1; i < count; ++i)
        bad.pointers[0x200 + (i - 1) * 0x40 + field] = 0x200 + i * 0x40;
      check(refused(bad.file()), field == 8 ? "a deeply nested joint tree is refused" : "a long joint chain is refused");
    }
    bad = with_child;
    bad.pointers[0x48] = 0x140;  // MatAnimJoint -> MatAnim -> TexAnim
    bad.pointers[0x148] = 0x160;
    put32(bad.data, 0x174, 257u << 16);
    check(refused(bad.file()), "an oversized animation image count is refused");
    put32(bad.data, 0x174, 1u << 16);
    bad.pointers[0x16c] = 0x190;
    bad.pointers[0x190] = 0x1a0;
    bad.pointers[0x1a0] = 0x1e0;
    put32(bad.data, 0x1a4, 64u << 16 | 64u);
    check(refused(bad.file()), "a texture whose pixels overrun the data block is refused");
    auto padded = mod;
    padded.push_back(0);
    check(refused(padded), "the published file has the loader's exact length");

    auto named = main_menu(10, 20);
    named.roots.emplace_back("mnNameAutoNameUs", 0x300);
    named.data.resize(0xb00);
    for (uint32_t i = 0; i < 126; ++i) {
      const uint32_t at = 0x600 + i * 8;
      named.pointers[0x300 + i * 4] = at;
      named.data[at] = 0x82;
      named.data[at + 1] = uint8_t(0x40 + i);
    }
    auto names_base = named.file();
    auto names = names_base;
    check(mm::apply_part({mm::PartKind::MainMenu, names}, &names_base), "Name Entry can use a bounded Random list");
    names_base = names;
    std::fill_n(named.data.begin() + 0x600, 9, 0x82);
    check(!mm::apply_part({mm::PartKind::MainMenu, named.file()}, &names_base) && names_base == names,
          "Name Entry cannot copy an oversized Random name");
    named.data[0x602] = 0;
    named.data[0x608] = 0;
    check(!mm::apply_part({mm::PartKind::MainMenu, named.file()}, &names_base) && names_base == names,
          "Name Entry cannot install a Random list that runs out of choices");
    auto lit = main_menu(10, 20);
    lit.roots.emplace_back("ScMenMain_scene_lights", 0x100);
    lit.pointers[0x100] = 0x110;
    lit.pointers[0x110] = 0x120;
    auto lit_base = lit.file();
    lit.pointers.erase(0x100);
    lit.pointers.erase(0x110);
    check(!mm::apply_part({mm::PartKind::MainMenu, lit.file()}, &lit_base),
          "the main menu requires at least one light");

    auto skin = main_menu(30, 40);
    auto stock = main_menu(10, 20);
    for (auto* dat : {&skin, &stock}) dat->roots.emplace_back("MenMainCursor_Top_matanim_joint", 0x100);
    labels(skin, 0x40, 85, 3, 41);
    labels(skin, 0x100, 3, 58, 42);
    labels(stock, 0x40, 85, 3, 51);
    labels(stock, 0x100, 3, 64, 52);
    auto online = stock.file();
    check(mm::apply_part({mm::PartKind::MainMenu, skin.file()}, &online, &why), "compose a pack onto Slippi's menu");
    if (online != stock.file()) {
      check(label_tone(online, 1, 85, 1) == 51 && label_tone(online, 1, 85, 2) == 51,
            "ordinary and online panel frames both come from the active menu");
      check(label_tone(online, 4, 3, 6) == 52 && label_tone(online, 4, 3, 11) == 52 &&
            label_tone(online, 4, 3, 7) == 52 && label_tone(online, 4, 3, 58) == 52,
            "ordinary, replaced and added cursor frames all come from the active menu");
    }
  }

  std::error_code ec;
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path dir = fs::current_path() / ("menu_mods_test_" + std::to_string(stamp));
  fs::create_directories(dir, ec);
  mm::configure((dir / L"settings.ini").u8string());
  check(mm::list().empty(), "nothing installed at first");
  std::vector<uint8_t> out;
  check(!mm::served("MnSlChr.usd", retail, &out), "nothing served at first");
  mm::Installed a;
  a.target = "MnSlChr.usd";
  a.name = "Blue CSS";
  a.file_id = 101;
  a.mod_id = 1;
  const auto first = archive("MnSelectChrDataTable", 70, 40, 0, 0x33);
  check(mm::install(a, first, retail, "", &why), "install");
  check(!mm::install(a, archive("MnSelectStageDataTable", 64, 16), retail, "", &why), "a wrong file is refused");
  check(mm::served("MnSlChr.usd", retail, &out) && out == first, "served");
  mm::Installed b = a;
  b.name = "Red CSS";
  b.file_id = 202;
  std::string replaced;
  const auto second = archive("MnSelectChrDataTable", 72, 40, 0, 0x44);
  check(mm::install(b, second, retail, "", &why, &replaced) && replaced == "Blue CSS", "a second replaces the first");
  check(mm::list().size() == 1 && mm::list()[0].file_id == 202, "one a file");
  check(!fs::exists(dir / L"MenuMods" / L"m101.dat"), "the first's file is gone");
  check(mm::served("MnSlChr.usd", retail, &out) && out == second, "the second is served");
  // Read again from disk.
  mm::configure((dir / L"settings.ini").u8string());
  check(mm::list().size() == 1 && mm::list()[0].name == "Red CSS", "kept across runs");
  // A file changed on disk is not served.
  {
    std::fstream f(dir / L"MenuMods" / L"m202.dat", std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(0x30);
    f.put((char)0x77);
  }
  check(!mm::served("MnSlChr.usd", retail, &out), "a changed file falls back to the disc's");
  std::string target;
  check(mm::remove("m202", &why, &target) && target == "MnSlChr.usd", "remove");
  check(mm::list().empty() && !fs::exists(dir / L"MenuMods" / L"m202.dat"), "removed with its file");
  check(!mm::remove("m202", &why), "removing twice");

  const auto store = dir / "MenuMods";
  const auto manifest = store / "installed.json";
  const auto staged = store / "installed.json.new";
  const auto write = [](const fs::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return bool(f);
  };
  check(mm::install(a, first, retail, "", &why), "seed the last good file");
  // A nonempty directory at the staging path makes the manifest write fail on every platform.
  check(fs::create_directory(staged) && write(staged / "block", first), "block the manifest staging path");
  check(!mm::install(b, second, retail, "", &why), "manifest write fails after a different DAT was staged");
  check(fs::exists(store / "m202.dat") && mm::list().size() == 1 && mm::list()[0].file_id == a.file_id &&
        mm::served(a.target, retail, &out) && out == first, "last good file serves despite the orphaned DAT");
  check(!mm::remove("m101", &why) && mm::served(a.target, retail, &out), "failed removal keeps the installed copy");
  check(!mm::install(a, second, retail, "", &why), "same ID manifest write fails after replacing the DAT");
  check(mm::served(a.target, retail, &out) && out == first, "same ID keeps the previous bytes and digest");
  mm::configure((dir / L"settings.ini").u8string());
  check(mm::served(a.target, retail, &out) && out == first, "restarting after the failed commit serves the old pack");
  fs::remove(staged / "block", ec);
  fs::remove(staged, ec);
  const auto previous = mm::candidate_for(a.target, "");
  check(mm::install(a, second, retail, "", &why), "same ID replacement retries successfully");
  check(previous && previous->bytes == first && mm::validate(a.target, *previous, retail),
        "a snapshot taken before replacement still has matching metadata and DAT bytes");
  check(mm::served(a.target, retail, &out) && out == second, "successful retry serves the new pack");
  check(!fs::exists(store / "m101.dat.previous"), "successful commit cleans up the backup");

  // The old manifest omits the digest. It accepts a valid file and still checks its DAT structure.
  { std::ofstream f(manifest); f << R"({"mods":[{"id":"m101","target":"MnSlChr.usd","file_id":101},
    {"id":"m202","target":"MnSlChr.usd","file_id":202},{"id":"m303","target":"MnSlMap.usd"}]})"; }
  mm::configure((dir / "settings.ini").u8string());
  check(mm::list().size() == 1 && mm::list()[0].sha256.empty() && mm::served(a.target, retail, &out) && out == second,
        "legacy manifest, first entry wins, unsupported target ignored");
  check(write(store / "m101.dat", {0, 1, 2}), "seed a malformed installed DAT");
  check(!mm::served(a.target, retail, &out), "legacy record still checks archive structure");
  fs::remove(store / "m101.dat", ec);
  check(mm::list().size() == 1 && !mm::served(a.target, retail, &out), "missing file remains manageable");
  { std::ofstream f(manifest); f << "{bad json"; }
  mm::configure((dir / "settings.ini").u8string());
  check(mm::list().empty() && !mm::served(a.target, retail, &out), "malformed manifest is ignored");
  // Drive the same provider the game calls on boot, with publication initially
  // active to verify that refusal clears a previous alias as well.
  struct Boot {
    std::vector<uint8_t> retail, presentation;
    std::vector<std::string> logs;
  } boot{main_menu(10, 20).file(), {}, {}};
  const auto read_main = [](void* ctx, const char* name, uint8_t* bytes, uint32_t capacity, uint32_t* size) -> int32_t {
    if (std::strcmp(name, "MnMaAll.usd") && std::strcmp(name, "/mnmaall.usd")) return MU_CONTENT_MISSING;
    const auto& retail_main = static_cast<Boot*>(ctx)->retail;
    *size = uint32_t(retail_main.size());
    if (!bytes) return MU_CONTENT_OK;
    if (capacity < *size) return MU_CONTENT_BUFFER_TOO_SMALL;
    std::copy(retail_main.begin(), retail_main.end(), bytes);
    return MU_CONTENT_OK;
  };
  const auto present = [](void* ctx, const char*, const uint8_t* bytes, uint32_t size) -> int32_t {
    auto& presentation = static_cast<Boot*>(ctx)->presentation;
    if (!size) presentation.clear();
    else presentation.assign(bytes, bytes + size);
    return MU_CONTENT_OK;
  };
  const MuContentServices services{&boot, read_main, [](void*, const char*) -> int32_t { return false; }, present,
    [](void* ctx, const char* line) { static_cast<Boot*>(ctx)->logs.emplace_back(line); },
    nullptr, read_main, present};
  const auto settings = (dir / "settings.ini").u8string();
  mm::configure(settings, &services);
  mm::Installed main;
  main.target = "MnMaAll.usd";
  main.file_id = 105;
  const auto good = main_menu(30, 40).file();
  auto source = main_menu(30, 40);
  source.pointers[8] = 0x100;
  const auto duplicate = duplicate_relocation(source.file());
  check(!mm::install_parts(main, {{mm::PartKind::MainMenu, duplicate}}, &why) && mm::list().empty(),
        "installation refuses to commit a composite with a duplicate relocation");
  check(mm::install_parts(main, {{mm::PartKind::MainMenu, good}}, &why), "the store commits a valid main menu part");
  auto provider = mm::provider(&services, [] { return true; });
  provider.refresh(provider.ctx, MU_CONTENT_BOOT, 0, nullptr);
  check(!boot.presentation.empty() && boot.presentation != boot.retail, "a valid stored pack is published on boot");
  const std::vector<uint8_t> truncated(good.begin(), good.begin() + 31);
  const std::vector<uint8_t> junk{0xf5, 0xc8, 0x3c, 0x8f, 0xcf, 0x06, 0xff, 0xa3};
  for (const auto& damaged : {truncated, junk, duplicate}) {
    const auto& committed = damaged == duplicate ? duplicate : good;
    const auto hash = host::http::sha256_hex(committed.data(), committed.size());
    check(write(store / ("main-m105-" + hash + ".part"), damaged), "write a damaged stored fixture");
    {
      std::ofstream f(manifest);
      f << R"({"mods":[{"id":"main-m105","target":"MnMaAll.usd","file_id":105,"part":"main","size":)"
        << committed.size() << R"(,"sha256":")" << hash << R"("}]})";
    }
    boot.logs.clear();
    mm::configure(settings, &services);
    if (damaged != truncated) provider = mm::provider(&services, [] { return true; });
    provider.refresh(provider.ctx, MU_CONTENT_BOOT, 0, nullptr);
    provider.refresh(provider.ctx, MU_CONTENT_BEFORE_OPEN, 0, "/mnmaall.usd");
    const auto rows = mm::list();
    check(boot.presentation.empty(), "boot and the next menu open use retail after a broken part");
    check(rows.size() == 1 && rows.front().broken && mm::remove(rows.front().id, &why),
          "the broken part remains available to restore Default");
    check(std::count_if(boot.logs.begin(), boot.logs.end(), [](const std::string& line) {
            return line.find("is broken; using default") != line.npos;
          }) == 1, "a broken part is logged once");
  }
  fs::remove_all(dir, ec);

  if (g_failures == 0) std::printf("menu_mods_test: all passed\n");
  return g_failures == 0 ? 0 : 1;
}
