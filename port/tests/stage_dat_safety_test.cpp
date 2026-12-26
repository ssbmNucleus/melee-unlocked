// SPDX-License-Identifier: GPL-2.0-or-later
#include "stage_dat_safety.h"
#include "stage_graft.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>

static void put(std::vector<uint8_t>& b, size_t at, uint32_t n) {
  b[at] = n >> 24; b[at+1] = n >> 16; b[at+2] = n >> 8; b[at+3] = n;
}
// Three public gameplay roots; one model, one joint and an arbitrary render mesh.
static std::vector<uint8_t> fixture(uint32_t shift, uint8_t mesh) {
  const uint32_t size = 384 + shift;
  const std::vector<uint32_t> reloc{8+shift, 48+shift, 96+16+shift};
  const std::vector<std::pair<std::string,uint32_t>> roots{{"map_head",shift},{"coll_data",256+shift},{"grGroundParam",288+shift}};
  const size_t table = 32 + size + reloc.size()*4, strings = table + roots.size()*8;
  std::vector<uint8_t> b(strings,0);
  for (const auto& r:roots) b.insert(b.end(),r.first.c_str(),r.first.c_str()+r.first.size()+1);
  put(b,0,(uint32_t)b.size()); put(b,4,size); put(b,8,(uint32_t)reloc.size()); put(b,12,(uint32_t)roots.size());
  put(b,32+shift+8,48+shift); put(b,32+shift+12,1);
  put(b,32+shift+48,96+shift); put(b,32+shift+96+16,192+shift);
  b[32+192+shift]=mesh;
  for(size_t i=0;i<reloc.size();++i) put(b,32+size+4*i,reloc[i]);
  uint32_t name=0;
  for(size_t i=0;i<roots.size();++i) { put(b,table+8*i,roots[i].second); put(b,table+8*i+4,name); name+=(uint32_t)roots[i].first.size()+1; }
  return b;
}
// A small archive: its data block, the relocated words, roots, and references to other files (each a
// chain of slots, linked as the format links them: each slot holds the next one's offset, 0xFFFFFFFF
// ends it, and the extern entry names the first).
struct Dat {
  std::vector<uint8_t> data;
  std::set<uint32_t> relocs;
  std::vector<std::pair<std::string, uint32_t>> roots;
  std::vector<std::pair<std::string, std::vector<uint32_t>>> externs;
  explicit Dat(uint32_t size) : data(size, 0) {}
  void set(uint32_t at, uint32_t v) { put(data, at, v); }
  void ptr(uint32_t at, uint32_t to) { set(at, to); relocs.insert(at); }
  std::vector<uint8_t> build() {
    for (const auto& e : externs)
      for (size_t j = 0; j < e.second.size(); ++j) set(e.second[j], j + 1 < e.second.size() ? e.second[j + 1] : 0xFFFFFFFFu);
    std::vector<uint8_t> b(32, 0);
    b.insert(b.end(), data.begin(), data.end());
    for (uint32_t r : relocs) { b.resize(b.size() + 4); put(b, b.size() - 4, r); }
    std::string strings;
    const auto entry = [&](uint32_t at, const std::string& name) {
      b.resize(b.size() + 8); put(b, b.size() - 8, at); put(b, b.size() - 4, (uint32_t)strings.size());
      strings += name; strings.push_back('\0');
    };
    for (const auto& r : roots) entry(r.second, r.first);
    for (const auto& e : externs) entry(e.second.front(), e.first);
    b.insert(b.end(), strings.begin(), strings.end());
    put(b, 0, (uint32_t)b.size()); put(b, 4, (uint32_t)data.size()); put(b, 8, (uint32_t)relocs.size());
    put(b, 12, (uint32_t)roots.size()); put(b, 16, (uint32_t)externs.size());
    return b;
  }
};
// Pieces for restore_missing_models: map_head 0 lists `count` entries (up to 4) at kList, 52 bytes
// each; piece 0 is joint kJoint0 with mesh kMesh0 (first byte `mesh`), piece 1 joint kJoint1 with mesh
// kMesh1, which is also the root "PieceB_image_desc" when `desc` is set. `modelled`: piece 1's entry
// has its joint. coll_data kColl (its first byte `coll`), grGroundParam kParam.
constexpr uint32_t kList = 64, kJoint0 = 288, kJoint1 = 352, kMesh0 = 448, kMesh1 = 480, kColl = 512,
                   kParam = 576, kSize = 640;
static Dat pieces(uint32_t count, bool modelled, uint8_t mesh, bool desc, uint8_t coll = 0) {
  Dat d(kSize);
  d.ptr(8, kList); d.set(12, count);
  d.ptr(kList, kJoint0);
  if (modelled && count > 1) d.ptr(kList + 52, kJoint1);
  d.ptr(kJoint0 + 16, kMesh0); d.ptr(kJoint1 + 16, kMesh1);
  d.data[kMesh0] = mesh; d.data[kMesh1] = 0xB1; d.data[kColl] = coll;
  d.roots = {{"map_head", 0}, {"coll_data", kColl}, {"grGroundParam", kParam}};
  if (desc) d.roots.push_back({"PieceB_image_desc", kMesh1});
  return d;
}
static std::vector<uint8_t> two_pieces(uint32_t count, bool modelled, uint8_t mesh, bool desc, uint8_t coll = 0) {
  return pieces(count, modelled, mesh, desc, coll).build();
}
static void pointer(std::vector<uint8_t>& b, uint32_t field, uint32_t target) {
  using host::cosmetics::stage_safety::word;
  const uint32_t size = word(b.data()+4), count = word(b.data()+8);
  put(b,32ull+field,target);
  const size_t at=32ull+size+count*4ull;
  b.insert(b.begin()+at,4,0); put(b,at,field);
  put(b,0,(uint32_t)b.size()); put(b,8,count+1);
}
int main(int argc,char** argv) {
  using host::cosmetics::stage_safety::matches;
  std::string reason;
  // <original> <skin>: the skin as installed, then its online form (restore_gameplay).
  // <original> --exporter-flags <out>: the original with CLASSICAL_SCALE (0x8) and the root draw bits
  // (0x30000000) cleared on every joint, as some exporters write a stage, for a check on a real file.
  if(argc==3 || argc==4) {
    std::ifstream a(argv[1],std::ios::binary);
    const std::vector<uint8_t> clean{std::istreambuf_iterator<char>(a),{}};
    std::vector<uint8_t> skin;
    if(argc==4) {
      if(std::string(argv[2])!="--exporter-flags") return 2;
      host::cosmetics::stage_safety::Archive parsed{clean};
      if(!parsed.parse()) { std::printf("FAIL: original does not parse\n"); return 1; }
      skin=clean;
      for(uint32_t j:parsed.joint_offsets) put(skin,32ull+j+4,parsed.get(j+4)&~0x30000008u);
      std::ofstream(argv[3],std::ios::binary).write((const char*)skin.data(),(std::streamsize)skin.size());
      std::printf("%zu joints flagged\n",parsed.joint_offsets.size());
    } else {
      std::ifstream b(argv[2],std::ios::binary);
      skin.assign(std::istreambuf_iterator<char>(b),{});
    }
    const bool raw=matches(clean,skin,&reason);
    std::printf("as installed: %s: %s\n",raw?"PASS":"FAIL",reason.c_str());
    if(raw) return 0;
    std::vector<uint8_t> online;
    const bool ok=host::cosmetics::stage_safety::restore_gameplay(clean,skin,&online,&reason);
    std::printf("online form: %s: %s\n",ok?"PASS":"FAIL",reason.c_str());
    if(ok) return 0;
    // Then drawn over the original, as the game tries next: from the repaired copy, then the skin,
    // with the models the skin's file name (its stage) allows whole.
    const auto whole=host::cosmetics::stage_safety::visual_only_models(argc==3?argv[2]:argv[1]);
    for(const std::vector<uint8_t>* base:{&online,&skin}) {
      if(base->empty()) continue;
      std::vector<uint8_t> out; std::string note;
      const bool grafted=host::cosmetics::stage_safety::graft_visuals(clean,*base,&out,&note,whole);
      std::printf("drawn over the original (%s): %s: %s\n",base==&online?"repaired":"skin",grafted?"PASS":"FAIL",note.c_str());
      if(grafted) return 0;
    }
    return 1;
  }
  int failed=0;
  const auto check=[&](bool ok,const char* name) { if(!ok) { std::fprintf(stderr,"FAIL %s: %s\n",name,reason.c_str()); ++failed; } };
  auto a=fixture(0,1), b=fixture(32,2);
  check(matches(a,b,&reason),"relocated visual mesh");
  {
    using namespace host::cosmetics::stage_safety;
    auto omitted = a;
    // Remove the joint pointer and its relocation, as a stage skin can do.
    put(omitted, 32 + 48, 0);
    omitted.erase(omitted.begin() + 32 + 384 + 4, omitted.begin() + 32 + 384 + 8);
    put(omitted, 0, (uint32_t)omitted.size());
    put(omitted, 8, 2);
    std::vector<uint8_t> out;
    check(!matches(a, omitted, &reason), "an erased model is a gameplay difference");
    const bool grafted = graft_visuals(a, omitted, &out, &reason, {}, {0});
    check(grafted && matches(a, out, &reason), "hiding a piece retains its gameplay data");
    Archive served{out};
    const bool marked = served.parse() && served.roots.count(kHiddenModelsSymbol);
    check(marked && served.pointers.count(48) && served.get(48) == 96 &&
          served.bytes[32 + served.roots.at(kHiddenModelsSymbol)] == 1,
          "the original model stays loaded and only its drawing is disabled");
  }
  // A skin with no model for a piece is served as installed with the original's model put back,
  // not drawn: the stage's code makes and drives its pieces by number (0.1.1's Stadium and
  // Battlefield crashes).
  {
    using namespace host::cosmetics::stage_safety;
    const auto original = two_pieces(2, true, 0xA1, true);
    std::vector<uint8_t> out; std::string note;
    std::set<uint32_t> undrawn;
    check(restore_missing_models(original, original, &out, &note) && out.empty(), "nothing to restore in the original");
    const auto skin = two_pieces(2, false, 0xA2, true);
    const bool restored = restore_missing_models(original, skin, &out, &note, &undrawn);
    reason = note;
    Archive served{out};
    const bool reads = restored && served.parse();
    check(reads && undrawn == std::set<uint32_t>{1} && hidden_models(served) == std::set<uint32_t>{1},
          "a piece with no model is put back and marked not drawn");
    check(reads && served.get(kList) == kJoint0 && served.bytes[32 + kMesh0] == 0xA2,
          "the skin's own pieces and look stay as installed");
    const uint32_t joint = reads && served.pointers.count(kList + 52) ? served.get(kList + 52) : 0;
    check(joint >= kSize && served.pointers.count(joint + 16) && served.get(joint + 16) == kMesh1,
          "the put-back piece is the original's joint, its image descriptor the skin's of that name");
    check(reads && served.roots.at(kHiddenModelsSymbol) >= kSize, "the table of pieces not drawn is in added space");
    // Given back as an installed file, the copy's own table is one an installed file carries: left
    // out, and with every piece modelled nothing is marked.
    std::vector<uint8_t> again;
    check(reads && restore_missing_models(original, out, &again, &note) && [&] {
            Archive z{again};
            return z.parse() && !z.roots.count(kHiddenModelsSymbol) && z.pointers.count(kList + 52);
          }(),
          "a table of pieces not drawn that an installed file carries is not kept");
    const auto undrawn_of = [](const std::vector<uint8_t>& file) {
      Archive z{file};
      return z.parse() ? hidden_models(z) : std::set<uint32_t>{};
    };
    std::vector<uint8_t> online;
    const bool drawn_over = reads && graft_visuals(original, out, &online, &note, {}, hidden_models(served));
    if (!drawn_over) reason = note;
    check(drawn_over && undrawn_of(online) == std::set<uint32_t>{1} && matches(original, online, &reason),
          "drawn over the original, the put-back piece stays undrawn");
    // A shorter list: filled out to the original's length.
    const auto shorter = two_pieces(1, false, 0xA2, true);
    const bool filled = restore_missing_models(original, shorter, &out, &note);
    reason = note;
    check(filled && [&] {
            Archive z{out};
            if (!z.parse()) return false;
            const uint32_t h = z.roots.at("map_head"), list = z.get(h + 8);
            return z.get(h + 12) == 2 && z.get(list) == kJoint0 && z.pointers.count(list + 52) &&
                   hidden_models(z) == std::set<uint32_t>{1};
          }(),
          "a skin listing fewer pieces gets the original's for the rest");
    // A longer list than the original's keeps its length.
    const auto longer = two_pieces(3, false, 0xA2, true);
    check(restore_missing_models(original, longer, &out, &note) && [&] {
            Archive z{out};
            return z.parse() && z.get(z.roots.at("map_head") + 12) == 3 && hidden_models(z) == std::set<uint32_t>{1};
          }(),
          "a skin listing more pieces keeps them");
    // A skin that also changes the collision is still served (as installed): not refused.
    const auto moved = two_pieces(2, false, 0xA2, true, 7);
    check(restore_missing_models(original, moved, &out, &note) && out.size() > 32 + kColl && out[32 + kColl] == 7,
          "a skin with its own collision keeps it");
    // No root of the descriptor's name in the skin: the copy gets the name, so the stage's code finds it.
    const auto unnamed = two_pieces(2, false, 0xA2, false);
    check(restore_missing_models(original, unnamed, &out, &note) && [&] {
            Archive z{out};
            return z.parse() && z.roots.count("PieceB_image_desc") && z.roots.at("PieceB_image_desc") >= kSize &&
                   z.bytes[32 + z.roots.at("PieceB_image_desc")] == 0xB1; }(),
          "a descriptor the skin dropped comes back by name");

    // References to other files. The game's loader writes NULL into every slot of their chains
    // (lbArchive_InitializeDAT), so a copied slot holds 0 and is never also a pointer.
    const auto chains_of = [](const std::vector<uint8_t>& file, std::vector<std::vector<uint32_t>>* chains) {
      Archive z{file};
      return z.parse() && extern_chains(file, z, chains);
    };
    std::vector<std::vector<uint32_t>> chains;
    {
      // Corneria's piece 8 and Mute City's 30: the piece's own data holds such slots.
      Dat o = pieces(2, true, 0xA1, true);
      o.externs = {{"OtherFile_joint", {kJoint1 + 20, kJoint0 + 20}}};
      const auto referring = o.build();
      const bool ok = restore_missing_models(referring, skin, &out, &note);
      reason = note;
      Archive z{out};
      const bool r = ok && z.parse();
      const uint32_t j = r && z.pointers.count(kList + 52) ? z.get(kList + 52) : 0;
      check(j >= kSize && z.get(j + 20) == 0 && !z.pointers.count(j + 20) && z.get(j + 16) == kMesh1 &&
                hidden_models(z) == std::set<uint32_t>{1},
            "a reference to another file in a copied piece holds 0, as the game loads it");
      check(r && chains_of(out, &chains) && chains.empty() && z.get(kJoint0 + 20) == 0,
            "the original's references stay the original's");
    }
    {
      // Pokemon Stadium: entries the original lists with a slot naming another file's data, past the
      // end of a skin's shorter list.
      Dat o = pieces(4, true, 0xA1, true);
      o.externs = {{"GrPs_form_joint", {kList + 104, kList + 156 + 16}}};
      const auto four = o.build();
      const auto one = two_pieces(1, false, 0xA2, true);
      const bool ok = restore_missing_models(four, one, &out, &note, &undrawn);
      reason = note;
      check(ok && [&] {
              Archive z{out};
              if (!z.parse()) return false;
              const uint32_t h = z.roots.at("map_head"), list = z.get(h + 8);
              return z.get(h + 12) == 4 && list >= kSize && z.pointers.count(list + 52) &&
                     z.get(list + 104) == 0 && !z.pointers.count(list + 104) &&
                     z.get(list + 172) == 0 && !z.pointers.count(list + 172) &&
                     hidden_models(z) == std::set<uint32_t>{1} && undrawn == std::set<uint32_t>{1};
            }(),
            "a shorter list filled out from entries that name another file's data holds 0 there");
    }
    {
      // The skin's own list entries hold such a slot, and its list is filled out into new space: the
      // new list holds 0 there, and the skin's chain stays as installed.
      Dat s = pieces(1, false, 0xA2, true);
      s.externs = {{"Skin_ref", {kList + 20}}};
      const auto one = s.build();
      const bool ok = restore_missing_models(original, one, &out, &note);
      reason = note;
      Archive z{out};
      const bool r = ok && z.parse();
      const uint32_t list = r ? z.get(z.roots.at("map_head") + 8) : 0;
      check(r && list >= kSize && z.get(list + 20) == 0 && !z.pointers.count(list + 20) && z.get(list) == kJoint0 &&
                chains_of(out, &chains) && chains == std::vector<std::vector<uint32_t>>{{kList + 20}},
            "a skin entry's reference copied into a filled-out list holds 0");
    }
    {
      // A slot of the skin's chain that a put-back entry writes over leaves the chain.
      Dat s = pieces(2, false, 0xA2, true);
      s.externs = {{"Skin_ref", {kList + 52, kJoint0 + 24}}};
      bool ok = restore_missing_models(original, s.build(), &out, &note);
      reason = note;
      check(ok && chains_of(out, &chains) && chains == std::vector<std::vector<uint32_t>>{{kJoint0 + 24}} && [&] {
              Archive z{out};
              return z.parse() && z.get(kJoint0 + 24) == 0xFFFFFFFFu && z.pointers.count(kList + 52) &&
                     hidden_models(z) == std::set<uint32_t>{1};
            }(),
            "a chain loses the slot a put-back entry writes over");
      s.externs = {{"Skin_ref", {kList + 52}}};
      ok = restore_missing_models(original, s.build(), &out, &note);
      reason = note;
      check(ok && chains_of(out, &chains) && chains.size() == 1 && chains[0].size() == 1 && chains[0][0] >= kSize,
            "a chain left with no slot gets one in added space");
    }
    {
      // map_head's tables the game searches by address (+0x18 light overrides, +0x20 light
      // animations, whose lookup stops the game on a miss: Mute City's piece 30 owns its lights). The
      // original lists an object of the put-back piece (here its joint, flag 0x80000000); the served
      // table keeps the skin's entries and adds one for the copy.
      const auto with_table = [](Dat d) {
        d.data.resize(kSize + 64, 0);
        d.ptr(0x20, kSize); d.set(0x24, 2);
        d.ptr(kSize, kJoint0); d.set(kSize + 4, 0x40000000u);
        d.ptr(kSize + 8, kJoint1); d.set(kSize + 12, 0x80000000u);
        return d.build();
      };
      const auto listed = with_table(pieces(2, true, 0xA1, true));
      const auto listed_skin = with_table(pieces(2, false, 0xA2, true));
      const bool ok = restore_missing_models(listed, listed_skin, &out, &note);
      reason = note;
      check(ok && [&] {
              Archive z{out};
              if (!z.parse() || !z.pointers.count(0x20) || !z.pointers.count(kList + 52)) return false;
              const uint32_t table = z.get(0x20), j = z.get(kList + 52);
              return table >= kSize + 64 && z.get(0x24) == 3 && z.get(table) == kJoint0 && z.get(table + 4) == 0x40000000u &&
                     z.get(table + 8) == kJoint1 && z.get(table + 16) == j && z.pointers.count(table + 16) &&
                     z.get(table + 20) == 0x80000000u && j >= kSize + 64;
            }(),
            "a copied object the original's address tables list is listed for the copy");
    }
    {
      // A joint named by address across a piece's edge: piece 1's animation (entry +4: a list of
      // animated joints, one AObj) names piece 0's root joint as its object, the path it rides (aobj.c,
      // jobj.c; Mute City's cars ride joints of piece 30). The game finds that joint loaded by its
      // address, which a copy of either piece alone cannot give: refused, naming the place. With both
      // pieces put back, the copied animation names the copied joint.
      constexpr uint32_t kL = kSize, kAJ = kSize + 16, kAO = kSize + 48;
      const auto with_path = [&](Dat d) {
        d.data.resize(kSize + 64, 0);
        d.ptr(kList + 52 + 4, kL);
        d.ptr(kL, kAJ);
        d.ptr(kAJ + 8, kAO);
        d.ptr(kAO + 12, kJoint0);
        return d;
      };
      const auto path = with_path(pieces(2, true, 0xA1, false)).build();
      const std::string slot = host::cosmetics::stage_safety::graft_detail::hex(kAO + 12);
      bool refused = !restore_missing_models(path, with_path(pieces(2, false, 0xA1, false)).build(), &out, &note);
      reason = note;
      check(refused && note.find("names joint 0x120 of piece 0 by its address at 0x" + slot) != std::string::npos,
            "a piece whose animation names another piece's joint by address is not put back alone");
      Dat no_root = with_path(pieces(2, true, 0xA1, false));
      no_root.relocs.erase(kList);
      no_root.set(kList, 0);
      refused = !restore_missing_models(path, no_root.build(), &out, &note);
      reason = note;
      check(refused && note.find("joint 0x120 of the original's piece 0 is named by its address from 0x" + slot) != std::string::npos,
            "a piece whose joint another piece's animation names by address is not put back alone");
      Dat none = with_path(pieces(2, true, 0xA1, false));
      none.set(12, 0);
      const bool both = restore_missing_models(path, none.build(), &out, &note);
      reason = note;
      check(both && [&] {
              Archive z{out};
              if (!z.parse()) return false;
              const uint32_t list = z.get(8), aobj = z.get(z.get(z.get(list + 52 + 4)) + 8);
              return list != kList && z.get(aobj + 12) == z.get(list) && z.get(list) != kJoint0 && z.pointers.count(aobj + 12);
            }(),
            "with both pieces put back the copied animation names the copied joint");
    }
    {
      // A table of pieces not drawn that the installed file carries, pointing into the skin's own
      // list: never written to, never believed (pieces 0 and 1 would read as hidden), left out.
      Dat s = pieces(2, false, 0xA2, true);
      s.roots.push_back({kHiddenModelsSymbol, kList + 2});
      const auto carrying = s.build();
      const bool ok = restore_missing_models(original, carrying, &out, &note, &undrawn);
      reason = note;
      bool same = ok && out.size() >= 32 + kSize;
      for (uint32_t i = 0; same && i < kSize; ++i)
        if (i < kList + 52 || i >= kList + 104) same = carrying[32 + i] == out[32 + i];
      Archive z{out};
      check(same && z.parse() && z.roots.at(kHiddenModelsSymbol) >= kSize &&
                hidden_models(z) == std::set<uint32_t>{1} && undrawn == std::set<uint32_t>{1},
            "a carried table leaves the skin's data unchanged and is replaced by one made here");
      // Nothing missing: the file is still served without its table.
      Dat whole = pieces(2, true, 0xA2, true);
      whole.roots.push_back({kHiddenModelsSymbol, kList + 2});
      const auto complete = whole.build();
      const bool served_whole = restore_missing_models(original, complete, &out, &note, &undrawn);
      reason = note;
      Archive w{out};
      check(served_whole && w.parse() && !w.roots.count(kHiddenModelsSymbol) && undrawn.empty() &&
                std::equal(complete.begin() + 32, complete.begin() + 32 + kSize, out.begin() + 32),
            "a complete skin carrying a table is served without it");
    }
  }
  {
    using namespace host::cosmetics::stage_safety;
    auto clean=fixture(0,1), skin=fixture(32,2);
    put(clean,32+96+4,0x70000008u);
    put(skin,32+128+4,0x50000000u);
    std::vector<uint8_t> out; std::string note;
    check(graft_visuals(clean,skin,&out,&note),"graft skin with different opaque/translucent masks");
    check(word(out.data()+32+96+4)==0x50000008u,"skin draw masks survive while original transform flags stay");
    check(matches(clean,out,&reason),"draw-mask repair preserves gameplay");
    pointer(skin,224+4,128);
    check(graft_visuals(clean,skin,&out,&note),"mesh binding to a paired stage joint is supported");
    const uint32_t mesh=word(out.data()+32+96+16);
    check(word(out.data()+32+mesh+4)==96,"skin mesh binds to the original gameplay joint");
    check(matches(clean,out,&reason),"remapped mesh binding preserves gameplay");
  }
  {
    using namespace host::cosmetics::stage_safety;
    auto clean=fixture(0,1), skin=fixture(32,2);
    pointer(clean,96+8,320); pointer(clean,320+16,192); put(clean,32+320+4,8);
    pointer(skin,128+8,352); pointer(skin,352+16,224);
    std::vector<uint8_t> out; std::string note;
    check(graft_visuals(clean,skin,&out,&note),"exporter flag differences still pair an unchanged child transform");
    check(word(out.data()+32+320+16)!=0,"paired child keeps its skin mesh");
    check(word(out.data()+32+320+4)==8,"paired child retains original transform flags");
    check(matches(clean,out,&reason),"flag-tolerant pairing preserves gameplay");
  }
  {
    // A rebuilt stage that moved a platform's art half a unit (Animelee CE's Battlefield: 34.0 -> 33.5):
    // still the same joint, drawn at the original's transform.
    using namespace host::cosmetics::stage_safety;
    auto clean=fixture(0,1), skin=fixture(32,2);
    pointer(clean,96+8,320); pointer(clean,320+16,192);
    pointer(skin,128+8,352); pointer(skin,352+16,224);
    put(clean,32+320+48,0x42080000u);   // translate y 34.0
    put(skin,32+352+48,0x42060000u);    // 33.5
    std::vector<uint8_t> out; std::string note;
    check(graft_visuals(clean,skin,&out,&note),"a joint moved within tolerance still pairs");
    check(word(out.data()+32+320+16)!=0,"the near joint shows the skin mesh");
    check(word(out.data()+32+320+48)==0x42080000u,"the near joint keeps the original transform");
    check(matches(clean,out,&reason),"near pairing preserves gameplay");
    put(skin,32+352+48,0x42480000u);    // 50.0: another joint, not this one
    // (The fixture's child shares its parent's mesh, so the graft itself may pass; the child must not
    // be paired: it shows no skin mesh of its own.)
    check(!graft_visuals(clean,skin,&out,&note) || word(out.data()+32+320+16)==0,"a joint moved far is not paired");
  }
  {
    using namespace host::cosmetics::stage_safety;
    auto clean=fixture(0,1), skin=fixture(32,2);
    pointer(clean,40,320);   // bound the unused tail without adding a gameplay joint
    pointer(skin,128+8,352); pointer(skin,352+16,256);
    std::vector<uint8_t> out; std::string note;
    const bool grafted=graft_visuals(clean,skin,&out,&note);
    reason=note;
    check(!grafted,"a conversion missing skin geometry is refused");
    check(note.find("1 of the skin's 2 meshes")!=std::string::npos,"missing geometry is explained");
    check(out.empty(),"an incomplete skin cannot be served online");
  }
  {
    // Append one draw-only sibling without moving any original joint or gameplay object.
    auto scenery = a;
    const uint32_t size = 384, nr = 3;
    scenery.insert(scenery.begin() + 32 + size, 64, 0);
    scenery.insert(scenery.begin() + 32 + size + 64 + nr * 4, 8, 0);
    put(scenery, 0, (uint32_t)scenery.size()); put(scenery, 4, size + 64); put(scenery, 8, nr + 2);
    put(scenery, 32 + 96 + 12, size);
    put(scenery, 32 + size + 16, 192);
    put(scenery, 32 + size + 64 + nr * 4, 96 + 12);
    put(scenery, 32 + size + 64 + (nr + 1) * 4, size + 16);
    check(matches(a, scenery, &reason), "trailing scenery keeps original joint indices");
    auto dangerous = scenery; put(dangerous, 32 + size + 4, 0x4000);
    check(!matches(a, dangerous, &reason), "added spline is rejected");
    dangerous = scenery; put(dangerous, 32 + size + 16, 256);
    check(!matches(a, dangerous, &reason), "added scenery cannot reach collision data");
    dangerous = scenery; put(dangerous, 32 + size + 16, size);
    check(!matches(a, dangerous, &reason), "added scenery cannot reach itself");
    std::vector<uint8_t> grafted; std::string note;
    check(host::cosmetics::stage_safety::graft_visuals(a, scenery, &grafted, &note), "graft retains trailing scenery");
    check(matches(a, grafted, &reason), "grafted scenery retains gameplay proof");
  }
  auto changed=b; changed[32+256+32]=1;
  check(!matches(a,changed,&reason),"changed collision");
  changed=b; changed[32+288+32]=1;
  check(!matches(a,changed,&reason),"changed stage parameters");
  changed=b; changed[32+96+32+44]=1;
  check(!matches(a,changed,&reason),"changed platform transform");
  changed=b; put(changed,32+96+32+4,0x4000);
  check(!matches(a,changed,&reason),"spline behavior flag");
  changed=b; put(changed,32+96+32+4,0x10);
  check(!matches(a,changed,&reason),"hidden collision joint");
  // Stage exporters can change CLASSICAL_SCALE (0x8) on every joint. Online must
  // restore the original flag while keeping the skin's render mesh, rather than
  // either accepting changed transforms or discarding most meshes during grafting.
  {
    using host::cosmetics::stage_safety::restore_gameplay;
    auto exported = b;
    put(exported, 32 + 96 + 32 + 4, 0x30000008u);
    check(!matches(a, exported, &reason), "raw classical-scale change remains unsafe");
    std::vector<uint8_t> repaired;
    check(restore_gameplay(a, exported, &repaired, &reason), "restore exporter transform flag for online");
    check(matches(a, repaired, &reason), "repaired joint passes full gameplay comparison");
    check(repaired.size() == exported.size() && repaired[32 + 192 + 32] == 2,
          "repair retains the skin mesh and archive layout");
    check(host::cosmetics::stage_safety::word(repaired.data() + 32 + 96 + 32 + 4) == 0x30000000u,
          "repair retains visual flags and restores the original gameplay flags");
    auto moved = exported;
    moved[32 + 96 + 32 + 44] = 1;
    check(!restore_gameplay(a, moved, &repaired, &reason), "changed joint position still fails gameplay proof");
  }
  changed=b; put(changed,32+32+8,0xfffffffc);
  check(!matches(a,changed,&reason),"out of bounds pointer");
  changed=b; put(changed,16,1);
  check(!matches(a,changed,&reason),"external reference");
  changed=b; changed.resize(16);
  check(!matches(a,changed,&reason),"truncation");
  // A skin drawn over the original stage: the original's gameplay, the skin's mesh.
  {
    using host::cosmetics::stage_safety::graft_visuals;
    std::vector<uint8_t> out; std::string note;
    const bool grafted = graft_visuals(a, b, &out, &note);
    reason = note;
    check(grafted, "graft of a mesh-only skin");
    check(grafted && matches(a, out, &reason), "the grafted stage matches the original's gameplay");
    // The joint's mesh now points at the skin's mesh (its first byte is the skin's 2).
    const auto word = [&](size_t at) { return uint32_t(out[at]) << 24 | uint32_t(out[at+1]) << 16 | uint32_t(out[at+2]) << 8 | out[at+3]; };
    check(grafted && out.size() > a.size() && out[32 + word(32 + 96 + 16)] == 2, "the grafted joint draws the skin's mesh");
    auto moved = b; moved[32 + 256 + 32 + 0x10] = 1;   // a collision line range of the skin
    check(!graft_visuals(a, moved, &out, &note), "a skin that changes the collision is not grafted");
  }
  // Final Destination's models 4 to 9 belong to the match's background transformation (grlast.c), which
  // plays their animations by index and waits for each to end: only the backdrop (1, 2) is taken whole.
  check(host::cosmetics::stage_safety::visual_only_models("Sys/GrNLa.dat")==std::set<uint32_t>{1,2},
        "Final Destination takes only its backdrop whole");
  if(!failed) std::puts("stage gameplay safety tests passed");
  return failed?1:0;
}
