// Real-disc test for `stage_skin_missing_models()` across every retail stage `.dat`/`.usd`
// (`MELEE_TEST_ISO`; skips 77 without it; `--file <name>` runs one stage). Removes each modelled
// piece and truncates the model list at every length, verifying put-back address lookups (stage
// points, light overrides/loops, shadow flags, joint addresses) and that only `kNamed` pieces fail.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods.h"
#include "host.h"
#include "stage_graft.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

// The cosmetics sources this links log and read the disc through these; nothing here asks for a file.
namespace host {
void log(const char*, ...) {}
DiscFileResult disc_find_file(const std::string&, uint32_t*, uint32_t*) { return DiscFileResult::Missing; }
bool disc_read(uint32_t, void*, uint32_t) { return false; }
}  // namespace host

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using host::cosmetics::stage_safety::Archive;
namespace safety = host::cosmetics::stage_safety;

static uint32_t be(const Bytes& b, size_t at) {
  return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}
static void put(Bytes& b, size_t at, uint32_t x) { safety::graft_detail::put(b, at, x); }

static std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower((unsigned char)c));
  return s;
}

// The disc's stage files, by name, from its file table (12 bytes an entry).
static bool disc_stages(const std::string& iso, std::map<std::string, Bytes>* out) {
  std::ifstream in(fs::u8path(iso), std::ios::binary);
  if (!in) return false;
  Bytes head(8);
  in.seekg(0x424);
  in.read((char*)head.data(), 8);
  const uint32_t at = be(head, 0), size = be(head, 4);
  if (!in || size < 12 || size > (8u << 20)) return false;
  Bytes fst(size);
  in.seekg(at);
  in.read((char*)fst.data(), size);
  const uint32_t entries = be(fst, 8);
  if (!in || uint64_t(entries) * 12 > size) return false;
  for (uint32_t i = 1; i < entries; ++i) {
    const uint32_t w = be(fst, size_t(i) * 12);
    if (w >> 24) continue;
    const size_t name_at = size_t(entries) * 12 + (w & 0xFFFFFF);
    if (name_at >= fst.size()) continue;
    const std::string name((const char*)&fst[name_at], strnlen((const char*)&fst[name_at], fst.size() - name_at));
    const std::string low = lower(name);
    if (low.size() < 7 || low.compare(0, 2, "gr") != 0 ||
        (low.compare(low.size() - 4, 4, ".dat") != 0 && low.compare(low.size() - 4, 4, ".usd") != 0)) continue;
    const uint32_t offset = be(fst, size_t(i) * 12 + 4), length = be(fst, size_t(i) * 12 + 8);
    if (!length || length > (64u << 20)) continue;
    Bytes bytes(length);
    in.seekg(offset);
    in.read((char*)bytes.data(), length);
    if (!in) return false;
    (*out)[name] = std::move(bytes);
  }
  return !out->empty();
}

// A parsed file with its slots of references to other files (NULL once loaded).
struct File {
  Bytes bytes;
  Archive z;
  std::set<uint32_t> cleared;
  uint32_t head = 0, list = 0, count = 0;
  // Every joint of a model entry's tree: (entry, place in the order the game loads it: child first,
  // then next; an instance's child is not loaded, jobj.c JObjLoad).
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> joints;
  std::set<uint32_t> reachable;   // every object a root leads to: what the game can read
  explicit File(Bytes b) : bytes(std::move(b)), z{bytes} {}
  bool open() {
    if (!z.parse()) return false;
    std::vector<std::vector<uint32_t>> chains;
    if (!safety::extern_chains(bytes, z, &chains)) return false;
    for (const auto& chain : chains) cleared.insert(chain.begin(), chain.end());
    head = z.roots.at("map_head");
    list = z.get(head + 8);
    count = z.get(head + 12);
    for (uint32_t i = 0; i < count; ++i) {
      if (!ptr(list + i * 52)) continue;
      std::vector<uint32_t> todo{z.get(list + i * 52)};
      for (uint32_t place = 0; !todo.empty() && place < 65536;) {
        const uint32_t j = todo.back();
        todo.pop_back();
        if (!z.bounds(j, 64) || !joints.emplace(j, std::make_pair(i, place)).second) continue;
        ++place;
        if (ptr(j + 12)) todo.push_back(z.get(j + 12));
        if (ptr(j + 8) && !(z.get(j + 4) & 0x1000)) todo.push_back(z.get(j + 8));
      }
    }
    // What the game can read: the names it looks up in a stage file (HSD_ArchiveGetPublicAddress in
    // src/melee/gr), every pointer followed, but in map_head only the model list, the splines and the
    // stage points' pairs (it compares the other tables' keys with an address and sets a flag in the
    // materials listed, following neither).
    static const std::set<std::string> kNames = {"coll_data", "grGroundParam", "itemdata", "ALDYakuAll", "map_ptcl",
        "map_texg", "yakumono_param", "map_plit", "quake_model_set", "dynamicsdata_flag3", "dynamicsdata_flag4",
        "dynamicsdata_flag6", "dynamicsdata_shipflag", "SIS_GrHomerunData", "SIS_GrPStadiumData", "SIS_GrCorneriaData",
        "GrdIzumiStar_TopN_joint", "GrdIzumiKyoumen1_CMPR_image", "GrdIzumiShrine1_CMPR_image", "GrdIzumiStar1_CMPR_image",
        "GrdIzumi_cd_wt_GrdIzumiDummy1_1_image_desc", "GrdPStadiumBG_OVDummy_mat6962_GrdPStadiumDummy_0_image_desc"};
    std::vector<uint32_t> todo;
    for (const auto& [name, at] : z.roots) if (kNames.count(name)) todo.push_back(at);
    reachable.insert(head);
    for (uint32_t k : {0x08u, 0x10u}) if (ptr(head + k)) todo.push_back(z.get(head + k));
    uint32_t points, npoints;
    table(0x00, &points, &npoints);
    for (uint32_t i = 0; i < npoints && z.bounds(points + i * 12, 12); ++i)
      if (ptr(points + i * 12 + 4)) todo.push_back(z.get(points + i * 12 + 4));
    while (!todo.empty()) {
      const uint32_t at = todo.back();
      todo.pop_back();
      if (at >= z.size || !reachable.insert(at).second) continue;
      for (auto p = z.pointers.lower_bound(at); p != z.pointers.end() && *p < uint64_t(at) + z.extent(at); ++p)
        if (!cleared.count(*p)) todo.push_back(z.get(*p));
    }
    return true;
  }
  uint32_t holder(uint32_t at) const { return *std::prev(z.starts.upper_bound(at)); }
  std::string joint_name(uint32_t slot) const {   // the joint a slot names, by piece and place
    if (!ptr(slot)) return "nothing";
    const auto j = joints.find(z.get(slot));
    return j == joints.end() ? "a joint no piece's tree loads"
                             : "joint " + std::to_string(j->second.second) + " of piece " + std::to_string(j->second.first);
  }
  bool ptr(uint32_t at) const { return z.pointers.count(at) && !cleared.count(at); }
  void table(uint32_t field, uint32_t* at, uint32_t* n) const {   // a pointer may name offset 0
    *at = ptr(head + field) ? z.get(head + field) : 0;
    *n = ptr(head + field) && !cleared.count(head + field + 4) ? z.get(head + field + 4) : 0;
  }
  // Ground_801C34AC: the first entry for `joint`; its pairs as bytes (empty: no entry, "-" marks it).
  std::string points(uint32_t joint) const {
    uint32_t at, n;
    table(0x00, &at, &n);
    for (uint32_t i = 0; i < n && z.bounds(at + i * 12, 12); ++i) {
      const uint32_t e = at + i * 12;
      if (!ptr(e) || z.get(e) != joint) continue;
      const uint32_t pairs = z.get(e + 4), k = z.get(e + 8);
      std::string out = "count " + std::to_string(k) + (ptr(e + 4) ? ":" : ", no pairs:");
      if (ptr(e + 4) && z.bounds(pairs, uint64_t(k) * 4))
        out.append((const char*)bytes.data() + 32 + pairs, size_t(k) * 4);
      return out;
    }
    return "-";
  }
  // Ground_801C20E0 and Ground_801C43C4: the first 8-byte entry for `key`; its whole second word (the
  // game reads flag bits of it), "-": none, "pointer": the word is one.
  std::string flags(uint32_t field, uint32_t key) const {
    uint32_t at, n;
    table(field, &at, &n);
    for (uint32_t i = 0; i < n && z.bounds(at + i * 8, 8); ++i) {
      const uint32_t e = at + i * 8;
      if (!ptr(e) || z.get(e) != key) continue;
      return ptr(e + 4) ? "pointer" : safety::graft_detail::hex(z.get(e + 4));
    }
    return "-";
  }
  // grDatFiles_801C6228: listed for the shadow flag at load.
  bool shadow(uint32_t object) const {
    uint32_t at, n;
    table(0x28, &at, &n);
    for (uint32_t i = 0; i < n && z.bounds(at + i * 4, 4); ++i)
      if (ptr(at + i * 4) && z.get(at + i * 4) == object) return true;
    return false;
  }
  // The keys the game looks up for piece i: its root joint, and each light's description and first
  // animation (LightList {desc, anims}).
  struct Keys { uint32_t joint = 0; std::vector<uint32_t> descs, anims; };
  Keys keys(uint32_t i) const {
    Keys k;
    const uint32_t e = list + i * 52;
    if (ptr(e)) k.joint = z.get(e);
    if (!ptr(e + 0x18)) return k;
    for (uint32_t s = z.get(e + 0x18), n = 0; n < 256 && z.bounds(s, 4) && ptr(s); s += 4, ++n) {
      const uint32_t l = z.get(s);
      k.descs.push_back(ptr(l) ? z.get(l) : 0);
      k.anims.push_back(z.bounds(l, 8) && ptr(l + 4) && ptr(z.get(l + 4)) ? z.get(z.get(l + 4)) : 0);
    }
    return k;
  }
};

// The objects of piece i in `a` paired with those of the same piece in `b`, walked in step from the two
// model entries (a copy holds each pointer where the original does). False: they differ in shape.
static bool pair_objects(const File& a, const File& b, uint32_t i, std::map<uint32_t, uint32_t>* pairs) {
  std::vector<std::pair<uint32_t, uint32_t>> todo;
  for (uint32_t k = 0; k < 52; k += 4) {
    const uint32_t ea = a.list + i * 52 + k, eb = b.list + i * 52 + k;
    if (a.ptr(ea) != b.ptr(eb)) return false;
    if (a.ptr(ea)) todo.emplace_back(a.z.get(ea), b.z.get(eb));
  }
  while (!todo.empty()) {
    const auto [x, y] = todo.back();
    todo.pop_back();
    const auto known = pairs->find(x);
    if (known != pairs->end()) {
      if (known->second != y) return false;
      continue;
    }
    (*pairs)[x] = y;
    const uint32_t n = a.z.extent(x);
    for (auto p = a.z.pointers.lower_bound(x); p != a.z.pointers.end() && *p < uint64_t(x) + n; ++p) {
      if (a.cleared.count(*p)) continue;
      const uint32_t q = y + (*p - x);
      if (!b.ptr(q)) return false;
      todo.emplace_back(a.z.get(*p), b.z.get(q));
    }
  }
  return true;
}

struct Totals {
  size_t files = 0, cases = 0, pieces = 0, passed = 0, kept_checked = 0;
  std::map<std::string, size_t> census;
  std::vector<std::string> refused, wrong;
};

// What the game finds for piece i of `orig` and of `out` (pairs: the piece's objects).
static std::string compare_piece(const File& orig, const File& out, uint32_t i, const std::map<uint32_t, uint32_t>& pairs) {
  const auto ko = orig.keys(i), kn = out.keys(i);
  if (ko.descs.size() != kn.descs.size()) return "its light list differs in length";
  if (orig.points(ko.joint) != out.points(kn.joint)) return "its stage points differ";
  for (size_t l = 0; l < ko.descs.size(); ++l) {
    if (orig.flags(0x18, ko.descs[l]) != out.flags(0x18, kn.descs[l])) return "light " + std::to_string(l) + "'s overrides differ";
    if (orig.flags(0x20, ko.anims[l]) != out.flags(0x20, kn.anims[l])) return "light " + std::to_string(l) + "'s loop flag differs";
  }
  for (const auto& [x, y] : pairs)
    if (orig.shadow(x) != out.shadow(y)) return "the shadow flag of object 0x" + safety::graft_detail::hex(x) + " differs";
  return {};
}

// The joints the game finds by address (aobj.c, jobj.c, pobj.c and robj.c look a loaded joint up by its
// description's address): every slot of the original's that the game can reach and that names a joint
// of a piece's tree (not a link of the tree, an entry's root or a stage point's key, compared above)
// must name the same joint, by piece and place, in the served file: there in the copy (`pairs`) and,
// where the skin still reaches the object, at its own place (these skins keep the original's data).
static std::string identity(const File& orig, const File& out, const std::map<uint32_t, uint32_t>& pairs) {
  uint32_t points, npoints;
  orig.table(0x00, &points, &npoints);
  for (const uint32_t r : orig.z.pointers) {
    if (orig.cleared.count(r) || !orig.joints.count(orig.z.get(r))) continue;
    const uint32_t h = orig.holder(r);
    if (!orig.reachable.count(h)) continue;
    if (r >= orig.list && r < orig.list + uint64_t(orig.count) * 52) continue;
    if (r >= points && r < points + uint64_t(npoints) * 12) continue;
    if (orig.joints.count(h) && (r - h == 12 || (r - h == 8 && !(orig.z.get(h + 4) & 0x1000)))) continue;
    const std::string want = orig.joint_name(r);
    std::vector<uint32_t> views;
    if (const auto m = pairs.find(h); m != pairs.end()) views.push_back(m->second + (r - h));
    if (out.reachable.count(h) && h < out.z.size) views.push_back(r);
    for (const uint32_t v : views) {
      const std::string got = out.joint_name(v);
      if (got != want)
        return "0x" + safety::graft_detail::hex(r) + " names " + want + " by its address; served, 0x" +
               safety::graft_detail::hex(v) + " names " + got;
    }
  }
  return {};
}

// One skin of `orig` (`label`): put back, then (a) and (b) for each piece in `pieces`; the pieces the
// skin keeps (modelled, not in `pieces`) must find what they found.
static void check(const std::string& name, const File& orig, const Bytes& skin, const std::set<uint32_t>& pieces,
                  const std::string& label, Totals* t) {
  ++t->cases;
  std::vector<uint8_t> served;
  std::string detail;
  std::set<uint32_t> undrawn;
  t->pieces += pieces.size();
  if (!host::cosmetics::stage_skin_missing_models(orig.bytes, skin, &served, &detail, &undrawn) || served.empty()) {
    t->refused.push_back(name + " " + label + ": " + (served.empty() && detail.empty() ? "nothing put back" : detail));
    return;
  }
  std::vector<uint8_t> again;
  std::string note;
  std::map<std::string, size_t> census;
  if (safety::restore_missing_models(orig.bytes, skin, &again, &note, nullptr, &census))
    for (const auto& [rule, n] : census) t->census[rule] += n;
  File out{served};
  if (!out.open()) { t->wrong.push_back(name + " " + label + ": the served file does not read"); return; }
  std::map<uint32_t, uint32_t> all_pairs;
  size_t faithful = 0;
  for (const uint32_t i : pieces) {
    std::map<uint32_t, uint32_t> pairs;
    std::string why;
    if (!undrawn.count(i)) why = "not marked not drawn";
    else if (!pair_objects(orig, out, i, &pairs)) why = "its copy is not the original's shape";
    else why = compare_piece(orig, out, i, pairs);
    all_pairs.insert(pairs.begin(), pairs.end());
    if (why.empty()) ++faithful;
    else t->wrong.push_back(name + " " + label + " piece " + std::to_string(i) + ": " + why);
  }
  if (const std::string why = identity(orig, out, all_pairs); !why.empty())
    t->wrong.push_back(name + " " + label + ": " + why);
  else
    t->passed += faithful;
  for (uint32_t j = 0; j < orig.count && j < out.count; ++j) {
    if (pieces.count(j) || !orig.ptr(orig.list + j * 52) || !out.ptr(out.list + j * 52)) continue;
    const auto ko = orig.keys(j), kn = out.keys(j);
    std::string why;
    if (ko.joint != kn.joint || ko.descs != kn.descs || ko.anims != kn.anims) why = "its keys moved";
    else if (orig.points(ko.joint) != out.points(kn.joint)) why = "its stage points differ";
    for (size_t l = 0; why.empty() && l < ko.descs.size(); ++l)
      if (orig.flags(0x18, ko.descs[l]) != out.flags(0x18, kn.descs[l]) || orig.flags(0x20, ko.anims[l]) != out.flags(0x20, kn.anims[l]))
        why = "light " + std::to_string(l) + " finds other flags";
    ++t->kept_checked;
    if (!why.empty()) t->wrong.push_back(name + " " + label + " kept piece " + std::to_string(j) + ": " + why);
  }
}

// The file with entry i's model removed: the joint pointer gone and its relocation left out.
static Bytes without_model(const File& f, uint32_t i) {
  const uint32_t slot = f.list + i * 52, data = be(f.bytes, 4), relocations = be(f.bytes, 8);
  Bytes out;
  out.reserve(f.bytes.size());
  out.insert(out.end(), f.bytes.begin(), f.bytes.begin() + 32 + data);
  put(out, 32 + slot, 0);
  for (uint32_t r = 0; r < relocations; ++r) {
    const size_t at = 32 + size_t(data) + r * 4;
    if (be(f.bytes, at) != slot) out.insert(out.end(), f.bytes.begin() + at, f.bytes.begin() + at + 4);
  }
  out.insert(out.end(), f.bytes.begin() + 32 + data + size_t(relocations) * 4, f.bytes.end());
  put(out, 0, uint32_t(out.size()));
  put(out, 8, relocations - 1);
  return out;
}

int main(int argc, char** argv) {
  std::string only;
  for (int i = 1; i < argc; ++i)
    if (std::string(argv[i]) == "--file" && i + 1 < argc) only = lower(argv[++i]);
  const char* iso = std::getenv("MELEE_TEST_ISO");
  if (!iso || !*iso) { std::puts("skipped: MELEE_TEST_ISO does not name the disc"); return 77; }
  std::map<std::string, Bytes> stages;
  if (!disc_stages(iso, &stages)) { std::printf("cannot read the stage files of %s\n", iso); return 1; }
  Totals removed, cut;
  size_t files = 0;
  for (auto& [name, bytes] : stages) {
    if (!only.empty() && lower(name) != only) continue;
    File orig{bytes};
    if (!orig.open()) continue;   // not a stage file (no map_head, coll_data and grGroundParam)
    ++files;
    // Each piece with a model, removed and put back.
    for (uint32_t i = 0; i < orig.count; ++i)
      if (orig.ptr(orig.list + i * 52)) check(name, orig, without_model(orig, i), {i}, "without piece " + std::to_string(i) + "'s model", &removed);
    // The list cut short at every length: every piece past it with a model is put back.
    for (uint32_t k = 0; k < orig.count; ++k) {
      Bytes skin = bytes;
      put(skin, 32 + orig.head + 12, k);
      std::set<uint32_t> pieces;
      for (uint32_t i = k; i < orig.count; ++i)
        if (orig.ptr(orig.list + i * 52)) pieces.insert(i);
      if (!pieces.empty()) check(name, orig, skin, pieces, "with its list cut to " + std::to_string(k), &cut);
    }
  }
  std::printf("%zu stage files\n", files);
  std::printf("each piece's model removed: %zu pieces, %zu put back faithfully; %zu kept pieces checked\n",
              removed.pieces, removed.passed, removed.kept_checked);
  std::printf("lists cut short: %zu cuts, %zu pieces put back, %zu faithfully; %zu kept pieces checked\n",
              cut.cases, cut.pieces, cut.passed, cut.kept_checked);
  std::map<std::string, size_t> census = removed.census;
  for (const auto& [rule, n] : cut.census) census[rule] += n;
  std::puts("references of the original's into the copies, by rule (removed and cut cases together):");
  for (const auto& [rule, n] : census) std::printf("  %8zu  %s\n", n, rule.c_str());
  // The pieces that cannot be put back faithfully, each refused with the place named: joints the game
  // finds by address across the piece's edge (stage_graft.h, step 1b). Mute City's cars (36, 37) ride
  // joints of piece 30; piece 33 of Big Blue's Adventure route (GrNBr.dat) names joints of 31. A skin
  // missing one of them gets the standard stage. Any other refusal, or one of these no longer
  // refused, fails.
  static const std::set<std::string> kNamed = {
      "GrMc.dat without piece 30's model", "GrMc.dat without piece 36's model", "GrMc.dat without piece 37's model",
      "GrMc.dat with its list cut to 31", "GrMc.dat with its list cut to 32", "GrMc.dat with its list cut to 33",
      "GrMc.dat with its list cut to 34", "GrMc.dat with its list cut to 35", "GrMc.dat with its list cut to 36",
      "GrMc.dat with its list cut to 37", "GrNBr.dat without piece 31's model", "GrNBr.dat without piece 33's model",
      "GrNBr.dat with its list cut to 32", "GrNBr.dat with its list cut to 33"};
  size_t failures = 0, named = 0;
  std::set<std::string> seen;
  for (const Totals* t : {&removed, &cut}) {
    for (const auto& line : t->refused) {
      const std::string label = line.substr(0, line.find(": "));
      const bool expected = kNamed.count(label) && line.find("by its address") != std::string::npos;
      std::printf("REFUSED%s %s\n", expected ? " (named)" : "", line.c_str());
      seen.insert(label);
      if (expected) ++named; else ++failures;
    }
    for (const auto& line : t->wrong) { std::printf("WRONG %s\n", line.c_str()); ++failures; }
  }
  if (only.empty())
    for (const auto& label : kNamed)
      if (!seen.count(label)) { std::printf("NOT REFUSED %s (named as refused)\n", label.c_str()); ++failures; }
  if (!files) { std::puts("no stage file read"); return 1; }
  std::printf("%zu refused cases, all named; %s\n", named,
              failures ? "FAILED" : "every other piece put back faithfully");
  return failures ? 1 : 0;
}
