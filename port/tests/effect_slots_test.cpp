// An effect file's slots (runtime/host/effect_slots.h): which bytes each slot owns, which slots a mod
// changes, whether it keeps the disc file's layout, and a file made slot by slot.
//   effect_slots_test             a small effect file made here (always)
//   effect_slots_test --real      the real files: the disc's (MELEE_TEST_ISO: every file the table
//                                 covers) and the effects study's (MU_FX_SLOTS_DIR, the folder holding
//                                 retail\, real-files\ and standin-data2\); skips (77) without either
// SPDX-License-Identifier: GPL-2.0-or-later
#include "effect_slots.h"
#include "effect_slots_fixture.h"
#include "disc_file_fixture.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace host::cosmetics::effect_slots;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

namespace {

using effect_slots_fixture::get32;
using effect_slots_fixture::put32;
using effect_slots_fixture::Made;
using effect_slots_fixture::make;

bool same(const std::vector<std::string>& a, const std::vector<std::string>& b) { return a == b; }

std::vector<uint8_t> animation_streams(const std::vector<uint32_t>& links, uint32_t leaves,
                                       uint32_t file_size = 0) {
  constexpr char root_name[] = "effectDataTable";
  const uint32_t first = 8 + uint32_t(links.size()) * 4;
  const uint32_t metadata = 0x20 + uint32_t(links.size()) * 4 + 8 + sizeof(root_name);
  const uint32_t size = file_size ? file_size - metadata : first + 4 * leaves;
  std::vector<uint8_t> bytes(size + metadata);
  put32(bytes, 0, uint32_t(bytes.size()));
  put32(bytes, 4, size);
  put32(bytes, 8, uint32_t(links.size()));
  put32(bytes, 12, 1);
  for (uint32_t i = 0; i < links.size(); ++i) {
    put32(bytes, 0x20 + 8 + i * 4, first + links[i] * 4);
    put32(bytes, 0x20 + size + i * 4, 8 + i * 4);
  }
  for (uint32_t i = 0; i < leaves; ++i)
    put32(bytes, 0x20 + first + i * 4, 0x7F123400);
  std::memcpy(bytes.data() + bytes.size() - sizeof(root_name), root_name, sizeof(root_name));
  return bytes;
}

int merged_streams() {
  auto stock = animation_streams({0, 1, 2}, 3);
  const auto merged = animation_streams({0, 0, 0}, 1, 512);
  std::vector<uint8_t> output;
  std::string reason;
  CHECK(normalize_layout(stock, merged, &output, &reason) && output == stock);
  stock[0x20 + 8 + 3 * 4] ^= 1;
  CHECK(!normalize_layout(stock, merged, &output, &reason) &&
        reason.find("merges effect objects with different data") != std::string::npos);
  CHECK(!normalize_layout(animation_streams({0, 0, 1}, 2), animation_streams({0, 1, 1}, 2), &output, &reason) &&
        reason.find("changes which effect objects are shared") != std::string::npos);

  // The last stock leaf is visited first and is as long as the merged leaf.
  // A shorter stock leaf sharing that block must refuse a non-zero tail.
  const auto padded_stock = animation_streams({0, 1, 2}, 3, 512);
  auto padded_merge = animation_streams({0, 0, 0}, 1, 512 - 8);
  CHECK(normalize_layout(padded_stock, padded_merge, &output, &reason) && output == padded_stock);
  padded_merge[0x20 + get32(padded_merge, 4) - 1] = 1;
  CHECK(!normalize_layout(padded_stock, padded_merge, &output, &reason) &&
        reason.find("merges effect objects with different data") != std::string::npos &&
        output == padded_stock);

  std::vector<uint32_t> links(4096);
  for (uint32_t i = 0; i < links.size(); ++i) links[i] = i;
  stock = animation_streams(links, uint32_t(links.size()));
  std::fill(links.begin(), links.end(), 0);
  const auto largest = animation_streams(links, 1, 32u << 20);
  size_t tail_bytes = 0;
  CHECK(normalize_layout(stock, largest, &output, &reason, &tail_bytes) && output == stock);
  const uint32_t shared_leaf = 8 + 4 * uint32_t(links.size());
  CHECK(tail_bytes == get32(largest, 4) - shared_leaf - 2);
  std::printf("effect structure: shared-stream padding refused, %zu tail bytes inspected for %zu links\n",
              tail_bytes, links.size());
  return 0;
}

int structural() {
  const auto stock = make(0);
  auto recolored = stock.bytes;
  recolored[stock.image0] ^= 1;
  const auto moved = effect_slots_fixture::move_root(recolored, 40);
  std::string reason;
  std::vector<uint8_t> output;
  CHECK(normalize_layout(stock.bytes, moved, &output, &reason));
  CHECK(output == recolored);
  const uint32_t size = get32(moved, 4), reloc = 0x20 + size;
  const uint32_t command_bank = get32(moved, 0x20 + 40);
  const uint32_t texture_bank = get32(moved, 0x24 + 40);
  const uint32_t texture_group = texture_bank + get32(moved, 0x24 + texture_bank);
  const auto fails = [&](std::vector<uint8_t> bytes, const char* text) {
    output = recolored;
    reason.clear();
    return !normalize_layout(stock.bytes, bytes, &output, &reason) &&
           output == recolored && reason.find(text) != std::string::npos;
  };
  for (size_t n = 0; n < moved.size(); ++n)
    CHECK(fails({moved.begin(), moved.begin() + n}, "size"));
  const size_t names = moved.size() - sizeof("effCaptainDataTable");
  for (size_t n = 0x20; n < moved.size(); ++n) {
    std::vector<uint8_t> cut(moved.begin(), moved.begin() + n);
    put32(cut, 0, uint32_t(n));
    CHECK(fails(std::move(cut), n < names ? "counts" : n == names ? "root" : "name"));
  }
  auto hostile = [&](uint32_t offset, uint32_t value, const char* text) {
    auto bytes = moved;
    put32(bytes, offset, value);
    return fails(std::move(bytes), text);
  };
  const uint32_t count = get32(moved, 8), root = reloc + 4 * count;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t entry = reloc + i * 4;
    CHECK(hostile(entry, UINT32_MAX, "relocation"));
    CHECK(hostile(0x20 + get32(moved, entry), size, "pointer"));
  }
  CHECK(hostile(root, size, "root") && hostile(root + 4, UINT32_MAX, "root"));
  CHECK(hostile(0x20 + command_bank + 4, UINT32_MAX, "first ID"));
  CHECK(hostile(0x20 + command_bank + 8, UINT32_MAX, "count"));
  for (uint32_t i = 0; i < 4; ++i)
    CHECK(hostile(0x20 + command_bank + 12 + 4 * i, UINT32_MAX, "outside"));
  CHECK(hostile(0x20 + texture_bank, UINT32_MAX, "count"));
  for (uint32_t i = 0; i < 2; ++i) {
    CHECK(hostile(0x20 + texture_bank + 4 + 4 * i, UINT32_MAX, "outside"));
    const uint32_t group = 0x20 + texture_group + i * 0x1c;
    CHECK(hostile(group, UINT32_MAX, "texture table"));
    CHECK(hostile(group + 0x0c, UINT32_MAX, "size"));
    CHECK(hostile(group + 0x18, UINT32_MAX, "outside"));
  }
  CHECK(hostile(0x20 + get32(moved, reloc + 20), 40, "cycle"));
  CHECK(hostile(4, UINT32_MAX, "counts"));
  CHECK(hostile(8, UINT32_MAX, "too many pointers"));
  CHECK(hostile(12, UINT32_MAX, "counts") && hostile(16, UINT32_MAX, "counts"));
  std::printf("effect structure: %zu truncations (%zu past the size check), %u hostile fields, relaid round trip\n",
              2 * moved.size() - 0x20, moved.size() - 0x20, 20 + 2 * count);
  return merged_streams();
}

int synthetic() {
  const Made retail = make(0);
  Layout layout;
  std::string error;
  CHECK(map_slots("efcadata.dat", retail.bytes, &layout, &error));
  CHECK(layout.target == "EfCaData.dat");
  CHECK(same(layout.slots, {"Falcon Punch", "Falcon Kick", kSharedSlot, kOtherSlot}));
  CHECK(layout.listed == std::vector<bool>({true, true, true, false}));
  // Even a newly registered move with two identical model types needs distinct, readable rows.
  ColorDraft draft;
  draft.stock = retail.bytes;
  draft.read_layers(layout, 0);
  CHECK(draft.layers.size() == 5);
  std::set<std::string> labels;
  for (const auto& l : draft.layers) {
    CHECK(!l.label.empty() && labels.insert(l.label).second);
    CHECK(l.label.find("Model") == std::string::npos && l.label.find("Tex") == std::string::npos);
  }
  ColorDraft named;
  named.stock = retail.bytes;
  named.read_layers(layout, 0, {{"m0", "Bird"}, {"g1", "Embers"}});
  CHECK(named.layers[0].label == "Bird" && named.layers[2].label == "Embers");
  CHECK(layout.owner[retail.gen4001] == 0);
  CHECK(layout.owner[retail.image0] == 2);    // group 0: Kick's 4000 and Punch's 4003
  CHECK(layout.owner[retail.model2] == 1);
  CHECK(layout.owner[retail.shared] == 2);    // models 1 (Punch) and 2 (Kick)
  CHECK(layout.owner[retail.kick] == 1);
  CHECK(layout.owner[4] == 3);                // the archive's header
  CHECK(!map_slots("EfZzData.dat", retail.bytes, &layout, &error));
  CHECK(map_slots("EfCaData.dat", retail.bytes, &layout, &error));

  Diff d;
  // A Punch generator's program: Falcon Punch, same layout.
  const Made punch = make(0, [](std::vector<uint8_t>& b, const Made& m) { b[m.gen4001] ^= 0x55; });
  CHECK(diff(layout, retail.bytes, punch.bytes, &d, &error));
  CHECK(d.keeps_layout && same(d.changed, {"Falcon Punch"}));
  // Kick's own model block and the shared image: Kick and Shared.
  const Made kick = make(0, [](std::vector<uint8_t>& b, const Made& m) { b[m.kick] ^= 1; b[m.image0] ^= 1; });
  CHECK(diff(layout, retail.bytes, kick.bytes, &d, &error));
  CHECK(d.keeps_layout && same(d.changed, {"Falcon Kick", kSharedSlot}));
  // A pointer moved (model 2's own block now model 0's): not the same layout.
  const Made moved = make(0, [](std::vector<uint8_t>& b, const Made& m) {
    put32(b, m.model2 + 0xC, get32(b, m.model2 + 0xC) - 0x70);
  });
  CHECK(diff(layout, retail.bytes, moved.bytes, &d, &error));
  CHECK(!d.keeps_layout && !d.relaid.empty());
  // The generator table's offsets changed: laid out anew.
  const Made table = make(0, [](std::vector<uint8_t>& b, const Made&) { b[0x20 + 0x48 + 12 + 3] ^= 0x40; });
  CHECK(diff(layout, retail.bytes, table.bytes, &d, &error));
  CHECK(!d.keeps_layout && d.relaid == "its generator table differs");
  // Laid out anew (16 bytes after the texture bank, every model pointer moved) with only the Punch
  // generator changed: compared by content, Falcon Punch alone.
  const Made relaid = make(16, [](std::vector<uint8_t>& b, const Made& m) { b[m.gen4001] ^= 0x55; });
  CHECK(diff(layout, retail.bytes, relaid.bytes, &d, &error));
  CHECK(!d.keeps_layout && same(d.changed, {"Falcon Punch"}));
  const Made relaid_kick = make(16, [](std::vector<uint8_t>& b, const Made& m) { b[m.kick] ^= 1; });
  CHECK(diff(layout, retail.bytes, relaid_kick.bytes, &d, &error));
  CHECK(!d.keeps_layout && same(d.changed, {"Falcon Kick"}));
  // Not an effect file.
  std::vector<uint8_t> junk(64, 0);
  CHECK(!diff(layout, retail.bytes, junk, &d, &error));

  // Made slot by slot: Punch from one mod, Kick and Shared from the other.
  std::vector<uint8_t> out;
  CHECK(compose(layout, retail.bytes, {&punch.bytes, &kick.bytes, &kick.bytes, nullptr}, &out, &error));
  CHECK(out[retail.gen4001] == punch.bytes[retail.gen4001] && out[retail.kick] == kick.bytes[retail.kick] &&
        out[retail.image0] == kick.bytes[retail.image0]);
  CHECK(diff(layout, retail.bytes, out, &d, &error));
  CHECK(d.keeps_layout && same(d.changed, {"Falcon Punch", "Falcon Kick", kSharedSlot}));
  // Kick from the Punch mod: the disc's Kick.
  CHECK(compose(layout, retail.bytes, {&punch.bytes, &punch.bytes, nullptr, nullptr}, &out, &error));
  CHECK(out == punch.bytes);
  CHECK(compose(layout, retail.bytes, {nullptr, nullptr, nullptr, nullptr}, &out, &error) && out == retail.bytes);
  CHECK(!compose(layout, retail.bytes, {&relaid.bytes, nullptr, nullptr, nullptr}, &out, &error));
  std::puts("effect_slots: slots owned, changes found by slot, layout kept or not, files made slot by slot");
  return structural();
}

// ---- the real files ----
bool read_file(const fs::path& p, std::vector<uint8_t>* out) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return false;
  out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

std::string joined(const std::vector<std::string>& v) {
  std::string s;
  for (const auto& x : v) s += (s.empty() ? "" : ", ") + x;
  return s.empty() ? "nothing" : s;
}

int real() {
  const char* iso = std::getenv("MELEE_TEST_ISO");
  const char* dir = std::getenv("MU_FX_SLOTS_DIR");
  if ((!iso || !*iso) && (!dir || !*dir)) {
    std::puts("MELEE_TEST_ISO and MU_FX_SLOTS_DIR unset; skipping the real files");
    return 77;
  }
  std::string error;
  if (iso && *iso) {
    // Every file the table covers maps, and each of its named slots holds something.
    for (const auto& target : table_files()) {
      std::vector<uint8_t> bytes;
      Layout layout;
      CHECK(disc_fixture::disc_file(iso, target, &bytes));
      if (!map_slots(target, bytes, &layout, &error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
      for (const auto& name : table_slots(target)) {
        const int i = layout.slot_index(name);
        if (i < 0 || !layout.listed[size_t(i)]) { std::fprintf(stderr, "%s: %s holds nothing\n", target.c_str(), name.c_str()); return 1; }
      }
      std::string line;
      for (size_t i = 0; i < layout.slots.size(); ++i)
        if (layout.listed[i]) line += (line.empty() ? "" : ", ") + layout.slots[i];
      std::printf("%s: %s\n", target.c_str(), line.c_str());
    }
  }
  if (dir && *dir) {
    const fs::path root = fs::u8path(dir);
    std::vector<uint8_t> ca, fx;
    Layout lca, lfx;
    CHECK(read_file(root / "retail" / "EfCaData.dat", &ca) && read_file(root / "retail" / "EfFxData.dat", &fx));
    CHECK(map_slots("EfCaData.dat", ca, &lca, &error) && map_slots("EfFxData.dat", fx, &lfx, &error));
    const auto check = [&](const Layout& l, const std::vector<uint8_t>& retail, const fs::path& file, Diff* d) {
      std::vector<uint8_t> mod;
      if (!read_file(file, &mod) || !diff(l, retail, mod, d, &error)) return false;
      std::printf("%s: %s, %s%s\n", file.filename().u8string().c_str(), joined(d->changed).c_str(),
                  d->keeps_layout ? "keeps the layout" : "laid out anew: ", d->relaid.c_str());
      return true;
    };
    Diff d;
    // The stand-in's Honduran Falcon Punch: the punch alone.
    CHECK(check(lca, ca, root / "standin-data2" / "files" / "EfCaData.dat", &d));
    CHECK(d.keeps_layout && same(d.changed, {"Falcon Punch"}));
    CHECK(check(lca, ca, root / "standin-data2" / "files" / "EfCaData-crimson.dat", &d));
    CHECK(d.keeps_layout && !d.changed.empty());
    // American Falcon Effects (16884): every slot, same layout; 16643 the same and its textures.
    CHECK(check(lca, ca, root / "real-files" / "16884.dat", &d));
    CHECK(d.keeps_layout);
    for (const auto& name : table_slots("EfCaData.dat")) CHECK(std::find(d.changed.begin(), d.changed.end(), name) != d.changed.end());
    CHECK(check(lca, ca, root / "real-files" / "16643.dat", &d));
    CHECK(d.keeps_layout);
    for (const auto& name : table_slots("EfCaData.dat")) CHECK(std::find(d.changed.begin(), d.changed.end(), name) != d.changed.end());
    // Blue Laser Ring (17101): Fox's Shine and laser ring.
    CHECK(check(lfx, fx, root / "real-files" / "17101.dat", &d));
    CHECK(d.keeps_layout && same(d.changed, {"Shine", "Laser ring"}));
    // The ones laid out anew, whichever file they are.
    for (const char* id : {"16641", "17113", "16765", "16863", "16895", "17117"}) {
      const fs::path file = root / "real-files" / (std::string(id) + ".dat");
      if (check(lca, ca, file, &d) || check(lfx, fx, file, &d)) CHECK(!d.keeps_layout);
      else std::printf("%s.dat: neither EfCaData nor EfFxData (%s)\n", id, error.c_str());
    }
  }
  std::puts("effect_slots: the real files' slots and changes as the study found them");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--real") == 0) return real();
  return synthetic();
}
