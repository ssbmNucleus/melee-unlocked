// A stage skin drawn over the original stage's gameplay. The served file is the original archive with
// only the meshes changed: every joint, transform, animation, collision line, gameplay table and
// pointer the game simulates with stays the original's, and each joint shows the skin's mesh (its
// display lists, materials and textures) with its rendering flags. Paired envelope bindings use
// the original bones. Supported trailing scenery and visual-only models are copied too.
// The result is checked against the
// original by stage_safety::matches, the same strict gameplay comparison every online stage passes,
// so it can only be used when the simulation provably cannot tell it from the original.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "stage_dat_safety.h"
#include "test_env.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace host::cosmetics::stage_safety {

namespace graft_detail {
inline void put(std::vector<uint8_t>& v, size_t at, uint32_t x) {
  v[at] = uint8_t(x >> 24); v[at + 1] = uint8_t(x >> 16); v[at + 2] = uint8_t(x >> 8); v[at + 3] = uint8_t(x);
}
// Joints carry their behaviour, not a mesh, at +16 when they are particle or spline joints.
constexpr uint32_t kBehaviourJoint = 0x20u | 0x4000u;
// The transform part of a joint (+20..+56: rotation, scale, translation) and its non-drawing flags:
// what pairs a skin joint with an original one when the skin removed some of their siblings.
constexpr uint32_t kDrawFlags = 0x6u | 0x80u | 0x100u | 0x10000u | 0x1C0000u | 0x70000000u;
inline float joint_float(const Archive& z, uint32_t at) {
  const uint32_t w = z.get(at);
  float f;
  std::memcpy(&f, &w, 4);
  return f;
}
// No rotation, unit scale, no translation (+20..+56), signed zeros included.
inline bool identity_transform(const Archive& z, uint32_t joint) {
  for (uint32_t k = 0; k < 9; ++k) {
    const float f = joint_float(z, joint + 20 + k * 4);
    if (std::fabs(f - ((k >= 3 && k < 6) ? 1.0f : 0.0f)) > 1e-6f) return false;
  }
  return true;
}
inline std::string hex(uint32_t x) {
  char text[12];
  std::snprintf(text, sizeof text, "%X", x);
  return text;
}
}  // namespace graft_detail

// Stage models the game only draws: the stage's code starts each one's animation and does nothing
// more with it (no joint looked up by index, no check for the animation's end, which on some stages
// draws a random number, no collision). From the stage code (gr*.c in the decomp). A skin's own
// version of such a model, with the scenery and animations it added, can be drawn whole.
inline std::set<uint32_t> visual_only_models(std::string stage_file) {
  for (char& c : stage_file) c = (char)std::tolower((unsigned char)c);
  const size_t slash = stage_file.find_last_of("/\\");
  if (slash != std::string::npos) stage_file = stage_file.substr(slash + 1);
  // Model 0 is never one: its joints are the stage's points (spawns, camera and blast lines).
  if (stage_file == "griz.dat" || stage_file == "griz.usd") return {1};       // Fountain of Dreams, grizumi.c
  // Yoshi's Story, grstory.c: 1 starts its animation and sets a drawing flag on its materials
  // (grStory_801E31C0, a null joint is skipped), and its updates are empty. 2 and 3 carry collision.
  if (stage_file == "grst.dat" || stage_file == "grst.usd") return {1};
  // Final Destination, grlast.c: 1 and 2 are the backdrop. 4 to 9 are not: the match's map init
  // (grLast_8021A9C4 -> grLast_8021B920) makes 4 to 8, the background transformation makes 9, plays
  // their animations 0 to 8 and waits for each to end (animate_all) before the next step, which draws
  // random numbers. A skin's copy with other animations crashed the swap (0.9.991 crash report).
  if (stage_file == "grnla.dat" || stage_file == "grnla.usd") return {1, 2};
  return {};
}

// `out` gets the grafted file; `note` says what was done or why it could not be. False leaves `out`
// empty: the caller serves the original stage, as before. `whole` (visual_only_models) are the
// models taken from the skin whole instead of joint by joint. Hidden models keep their retail
// objects, including any collision and animation, so they can still run their stage callbacks.
inline bool graft_visuals(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& skin,
                          std::vector<uint8_t>* out, std::string* note, const std::set<uint32_t>& whole = {},
                          const std::set<uint32_t>& hidden_models = {}) {
  using namespace graft_detail;
  out->clear();
  Archive a{clean}, b{skin};
  if (!a.parse()) { *note = "the original stage file is not one this reads"; return false; }
  if (!b.parse()) { *note = "the skin's stage tables are malformed or unsupported"; return false; }
  // A skin that changes the collision or the stage's parameters is another stage, not a new look:
  // drawn over the original's collision its platforms would sit where nobody stands. Compared by
  // content (MapCollData in mp/types.h: vertices, lines, line ranges, collision joints), not by file
  // layout, which a stage editor that saves the file again changes without changing the stage.
  {
    const uint32_t ca = a.roots.at("coll_data"), cb = b.roots.at("coll_data");
    auto same_bytes = [&](uint32_t x, uint32_t y, uint64_t n) {
      return a.bounds(x, n) && b.bounds(y, n) && !std::memcmp(a.bytes.data() + 32ull + x, b.bytes.data() + 32ull + y, n);
    };
    auto array = [&](uint32_t field, uint64_t stride) {   // the array a header field points at, by count
      const uint32_t count = a.get(ca + field + 4);
      if (count != b.get(cb + field + 4)) return false;
      if (!count) return true;
      if (!a.pointers.count(ca + field) || !b.pointers.count(cb + field)) return false;
      return same_bytes(a.get(ca + field), b.get(cb + field), count * stride);
    };
    // The collision groups by their line ranges and joint (+0..+20, +36..+40), not their bounding boxes
    // (+20..+36): the online form keeps the original's collision whole, so a skin saved with a larger
    // box (20XX's Battlefield alt 8AT) lines up exactly. Header +0x2C is not compared for the same
    // reason: 20XX's Yoshi's Story files store that header one field longer, with every point, line
    // and group the same.
    auto groups = [&]() {
      const uint32_t count = a.get(ca + 0x28);
      if (count != b.get(cb + 0x28)) return false;
      if (!count) return true;
      if (!a.pointers.count(ca + 0x24) || !b.pointers.count(cb + 0x24)) return false;
      const uint32_t ga = a.get(ca + 0x24), gb = b.get(cb + 0x24);
      for (uint32_t i = 0; i < count; ++i)
        if (!same_bytes(ga + i * 0x28, gb + i * 0x28, 20) || !same_bytes(ga + i * 0x28 + 36, gb + i * 0x28 + 36, 4))
          return false;
      return true;
    };
    const bool same = a.bounds(ca, 0x30) && b.bounds(cb, 0x30) &&
                      same_bytes(ca + 0x10, cb + 0x10, 0x14) &&
                      array(0x00, 8) && array(0x08, 16) && groups();
    if (!same) { *note = "the skin changes the stage's collision"; return false; }
    std::string why;
    Compare param{a, b, &why}; param.allow_visual = false;
    if (!param.object(a.roots.at("grGroundParam"), b.roots.at("grGroundParam"))) {
      *note = "the skin changes the stage's parameters: " + why;
      return false;
    }
  }
  const uint32_t ha = a.roots.at("map_head"), hb = b.roots.at("map_head");
  const uint32_t count = a.get(ha + 12);
  const uint32_t skin_count = b.get(hb + 12);
  if (!hidden_models.empty() && *hidden_models.rbegin() >= count) {
    *note = "a hidden stage model is outside the original map"; return false;
  }
  if (count != skin_count && (hidden_models.empty() || skin_count > count)) {
    *note = "the skin has a different number of stage models"; return false;
  }

  // 1. Pair the joints: each original joint with the skin joint at the same place, children matched by
  //    transform and flags so a removed sibling does not shift the rest. 0 = no counterpart.
  //    `tail`: nothing of the model comes after this joint's subtree but its later siblings. A skin
  //    branch hung after the last of them is added scenery (Compare::scenery), carried over below.
  std::map<uint32_t, uint32_t> pairs;
  std::map<uint32_t, uint32_t> scenery;   // original joint -> the skin's branch hung after it
  std::function<void(uint32_t, uint32_t, unsigned, bool)> walk = [&](uint32_t ja, uint32_t jb, unsigned depth, bool tail) {
    if (depth > 256 || pairs.size() > 16384 || pairs.count(ja)) return;
    pairs[ja] = jb;
    if (tail && jb && !a.pointers.count(ja + 12) && !a.get(ja + 12) && b.pointers.count(jb + 12))
      scenery[ja] = b.get(jb + 12);   // the skin's siblings after its counterpart of the last original joint here
    auto children = [](const Archive& z, uint32_t j) {
      std::vector<uint32_t> list;
      if (!j || !z.pointers.count(j + 8)) return list;
      for (uint32_t c = z.get(j + 8); list.size() < 4096; ) {
        list.push_back(c);
        if (!z.pointers.count(c + 12)) break;
        c = z.get(c + 12);
      }
      return list;
    };
    const std::vector<uint32_t> ca = children(a, ja), cb = children(b, jb);
    std::vector<bool> used(cb.size(), false);
    auto same = [&](uint32_t x, uint32_t y, bool flags) {
      const uint32_t mask = flags ? ~kDrawFlags : kBehaviourJoint;
      return (a.get(x + 4) & mask) == (b.get(y + 4) & mask) &&
             !std::memcmp(a.bytes.data() + 32ull + x + 20, b.bytes.data() + 32ull + y + 20, 36);
    };
    // A transform within a hair of the original's (a rebuilt stage saves -0.0 for 0.0, or moves a
    // platform's art half a unit to sit on its line): the same joint. The grafted file keeps the
    // original's transform, so the skin's mesh is drawn exactly where the collision is.
    auto near = [&](uint32_t x, uint32_t y) {
      if ((a.get(x + 4) & kBehaviourJoint) != (b.get(y + 4) & kBehaviourJoint)) return false;
      for (uint32_t k = 0; k < 9; ++k) {
        const float fa = joint_float(a, x + 20 + k * 4), fb = joint_float(b, y + 20 + k * 4);
        const float tolerance = k < 6 ? 0.02f : 1.0f;   // rotation and scale, then translation
        if (!(std::fabs(fa - fb) <= tolerance)) return false;
      }
      return true;
    };
    size_t next = 0;
    const bool child_tail = tail && !a.pointers.count(ja + 12);
    for (uint32_t x : ca) {
      uint32_t match = 0;
      // Prefer an exact flag match. Exporters also change transform/visibility
      // flags while retaining the same local transform; grafting never copies
      // those flags, so they must not prevent the matching mesh from drawing.
      for (int pass = 0; pass < 3 && !match; ++pass)
        for (size_t k = next; k < cb.size(); ++k)
          if (!used[k] && (pass < 2 ? same(x, cb[k], pass == 0) : near(x, cb[k]))) {
            match = cb[k]; used[k] = true; next = k + 1; break;
          }
      walk(x, match, depth + 1, child_tail);
    }
  };
  // 0. Models taken whole: everything the skin's model entry reaches, as long as none of it is a
  //    joint that spawns particles (a random number draw), a gameplay table, a slot filled from
  //    another file, or a joint of a model kept from the original. Otherwise that model is paired
  //    joint by joint like the rest.
  const std::set<uint32_t> gameplay_b = {b.roots.at("coll_data"), b.roots.at("grGroundParam")};
  // Image descriptors the stage code finds by their address: Stadium's jumbotron is the texture whose
  // descriptor is the file's GrdPStadiumBG_OVDummy..._image_desc root (grStadium_801D3138 compares the
  // pointers). A skin mesh using its own copy of such a root uses the original's, or the screen never
  // shows the picture the stage draws into it.
  std::map<uint32_t, uint32_t> shared_root;   // skin root object -> the original's root of that name
  for (const auto& [name, at] : b.roots) {
    static const std::string kDesc = "_image_desc";
    if (name.size() > kDesc.size() && name.compare(name.size() - kDesc.size(), kDesc.size(), kDesc) == 0 && a.roots.count(name))
      shared_root[at] = a.roots.at(name);
  }
  std::set<uint32_t> whole_joints;   // the skin's joints under the models asked for whole
  std::function<void(const Archive&, uint32_t, std::set<uint32_t>&, unsigned)> tree =
      [&](const Archive& z, uint32_t j, std::set<uint32_t>& into, unsigned depth) {
        for (; j && depth < 256 && into.size() < 16384 && into.insert(j).second; j = z.pointers.count(j + 12) ? z.get(j + 12) : 0)
          if (z.pointers.count(j + 8)) tree(z, z.get(j + 8), into, depth + 1);
      };
  for (uint32_t i : whole) {
    const uint32_t pb = b.get(hb + 8) + i * 52;
    if (i < skin_count && !hidden_models.count(i) && b.pointers.count(pb))
      tree(b, b.get(pb), whole_joints, 0);
  }
  // A model whose joints hold the stage's points (map header +0: spawns, camera, blast lines) is
  // gameplay whatever a table says.
  std::set<uint32_t> point_roots;
  for (const Archive* z : {&a, &b}) {
    const uint32_t h = z->roots.at("map_head");
    if (!z->pointers.count(h)) continue;
    const uint32_t sets = z->get(h), n = z->get(h + 4);
    for (uint32_t i = 0; i < n && i < 64; ++i)
      if (z->pointers.count(sets + i * 12)) point_roots.insert((z == &a ? 0x80000000u : 0u) | z->get(sets + i * 12));
  }
  std::map<uint32_t, uint32_t> whole_from;   // model index -> the skin's model entry
  std::set<uint32_t> copy;                   // skin objects to copy (their start offsets)
  for (uint32_t i : whole) {
    if (i >= skin_count || hidden_models.count(i)) continue;
    const uint32_t pa = a.get(ha + 8) + i * 52, pb = b.get(hb + 8) + i * 52;
    if ((a.pointers.count(pa) && point_roots.count(0x80000000u | a.get(pa))) || (b.pointers.count(pb) && point_roots.count(b.get(pb)))) continue;
    std::set<uint32_t> reach;
    std::vector<uint32_t> pending;
    for (uint32_t k = 0; k < 52; k += 4) if (b.pointers.count(pb + k)) pending.push_back(b.get(pb + k));
    bool ok = !pending.empty();
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (gameplay_b.count(at) || at >= b.size || (b.joint_offsets.count(at) && !whole_joints.count(at))) { ok = false; break; }
      if (shared_root.count(at)) continue;
      if (!reach.insert(at).second) continue;
      if (whole_joints.count(at) && (b.get(at + 4) & kBehaviourJoint)) { ok = false; break; }
      const uint32_t n = b.extent(at);
      if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p) pending.push_back(b.get(*p));
      if (reach.size() > 200000) ok = false;
    }
    if (!ok) continue;
    copy.insert(reach.begin(), reach.end());
    whole_from[i] = pb;
  }

  for (uint32_t i = 0; i < count; ++i) {
    if (whole_from.count(i) || hidden_models.count(i)) continue;
    const uint32_t pa = a.get(ha + 8) + i * 52, pb = b.get(hb + 8) + i * 52;
    if (!a.pointers.count(pa)) continue;
    walk(a.get(pa), i < skin_count && b.pointers.count(pb) ? b.get(pb) : 0, 0, true);
  }

  // 2. Skin meshes may bind to joints, as envelope-weighted stage geometry does.
  // Redirect those bindings to their paired original joints; never copy the skin's
  // gameplay skeleton. Unpaired bones and gameplay tables remain unsupported.
  std::map<uint32_t, uint32_t> original_joint;
  std::set<uint32_t> ambiguous_joints;
  for (const auto& [ja, jb] : pairs) if (jb) {
    if (!original_joint.emplace(jb, ja).second) ambiguous_joints.insert(jb);
  }
  for (uint32_t jb : ambiguous_joints) original_joint.erase(jb);
  std::map<uint32_t, uint32_t> mesh_of;   // original joint -> skin mesh offset, or UINT32_MAX for none
  std::set<uint32_t> paired_skin;
  for (const auto& [ja, jb] : pairs) if (jb) paired_skin.insert(jb);
  // A skin joint that moved its parent's mesh onto a new child of its own: the child has no
  // transform, no children and no behaviour, so its mesh drawn by the parent is the same picture
  // (Animelee's Yoshi's Story). Only when the parent has no mesh of its own in the skin.
  std::map<uint32_t, uint32_t> folded;   // original joint -> the skin child whose mesh it shows
  for (const auto& [ja, jb] : pairs) {
    if (!jb || (a.get(ja + 4) & kBehaviourJoint) || (b.get(jb + 4) & kBehaviourJoint) || b.pointers.count(jb + 16) ||
        !b.pointers.count(jb + 8))
      continue;
    uint32_t found = 0;
    int candidates = 0;
    for (uint32_t c = b.get(jb + 8), guard = 0; guard < 4096; ++guard) {
      if (!paired_skin.count(c) && !(b.get(c + 4) & kBehaviourJoint) && b.pointers.count(c + 16) &&
          !b.pointers.count(c + 8) && identity_transform(b, c)) {
        found = c; ++candidates;
      }
      if (!b.pointers.count(c + 12)) break;
      c = b.get(c + 12);
    }
    if (candidates == 1) folded[ja] = found;
  }
  for (const auto& [ja, jb] : pairs) {
    if (a.get(ja + 4) & kBehaviourJoint) continue;   // behaviour, not a mesh: untouched
    const uint32_t from = folded.count(ja) ? folded.at(ja) : jb;
    if (!from || (b.get(from + 4) & kBehaviourJoint) || !b.pointers.count(from + 16)) { mesh_of[ja] = UINT32_MAX; continue; }
    std::set<uint32_t> reach;
    std::vector<uint32_t> pending{b.get(from + 16)};
    bool ok = true;
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (gameplay_b.count(at) || at >= b.size) { ok = false; break; }
      if (b.joint_offsets.count(at)) {
        if (!original_joint.count(at)) ok = false;
        continue;
      }
      if (shared_root.count(at)) continue;
      if (!reach.insert(at).second) continue;
      const uint32_t n = b.extent(at);
      // A slot the loader fills in from another file would arrive empty in the copy.
      if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p)
        pending.push_back(b.get(*p));
      if (reach.size() > 200000) ok = false;
    }
    if (!ok) continue;   // keeps the original mesh
    mesh_of[ja] = b.get(from + 16);
    copy.insert(reach.begin(), reach.end());
  }

  // 2b. Added scenery: the skin's branch, its joints and their meshes, as long as it reaches no joint
  //     paired above, no particle or spline joint, no gameplay table and no slot filled from another
  //     file. Otherwise it is left out, as before.
  std::set<uint32_t> paired_b;
  for (const auto& [ja, jb] : pairs) if (jb) paired_b.insert(jb);
  std::set<uint32_t> scenery_joints;
  for (auto it = scenery.begin(); it != scenery.end();) {
    std::set<uint32_t> reach;
    std::vector<uint32_t> pending{it->second};
    bool ok = true;
    while (!pending.empty() && ok) {
      const uint32_t at = pending.back(); pending.pop_back();
      if (paired_b.count(at) || gameplay_b.count(at) || whole_joints.count(at) || at >= b.size) { ok = false; break; }
      if (shared_root.count(at)) continue;
      if (!reach.insert(at).second) continue;
      if (b.joint_offsets.count(at) && (b.get(at + 4) & kBehaviourJoint)) { ok = false; break; }
      const uint32_t n = b.extent(at);
      if (b.externs.lower_bound(at) != b.externs.end() && b.externs.lower_bound(at)->first < uint64_t(at) + n) { ok = false; break; }
      for (auto p = b.pointers.lower_bound(at); p != b.pointers.end() && *p < uint64_t(at) + n; ++p) pending.push_back(b.get(*p));
      if (reach.size() > 200000) ok = false;
    }
    if (!ok) { it = scenery.erase(it); continue; }
    for (uint32_t at : reach) if (b.joint_offsets.count(at)) scenery_joints.insert(at);
    copy.insert(reach.begin(), reach.end());
    ++it;
  }

  // 3. Lay the copied objects out after the original data: contiguous runs stay together, and each
  //    keeps its position modulo 32 (texture data must stay 32-byte aligned).
  std::vector<uint8_t> data(clean.begin() + 32, clean.begin() + 32 + a.size);
  std::map<uint32_t, uint32_t> moved;   // skin offset -> new offset
  for (auto it = copy.begin(); it != copy.end();) {
    const uint32_t run_start = *it;
    uint32_t run_end = run_start + b.extent(run_start);
    auto jt = std::next(it);
    while (jt != copy.end() && *jt == run_end) { run_end += b.extent(*jt); ++jt; }
    size_t base = (data.size() + 31) & ~size_t(31);
    base += run_start & 31;
    data.resize(base, 0);
    data.insert(data.end(), b.bytes.begin() + 32 + run_start, b.bytes.begin() + 32 + run_end);
    for (auto kt = it; kt != jt; ++kt) moved[*kt] = uint32_t(base + (*kt - run_start));
    it = jt;
  }
  data.resize((data.size() + 31) & ~size_t(31), 0);

  // 4. Relocations: the original's, the copied objects' own (moved), and each joint's new mesh.
  std::set<uint32_t> relocs(a.pointers.begin(), a.pointers.end());
  for (const auto& [from, to] : moved) {
    const uint32_t n = b.extent(from);
    for (auto p = b.pointers.lower_bound(from); p != b.pointers.end() && *p < uint64_t(from) + n; ++p) {
      const uint32_t at = to + (*p - from);
      const auto target = moved.find(b.get(*p));
      if (target != moved.end()) put(data, at, target->second);
      else if (shared_root.count(b.get(*p))) put(data, at, shared_root.at(b.get(*p)));
      else {
        const auto joint = original_joint.find(b.get(*p));
        if (joint == original_joint.end()) { *note = "a skin mesh points outside what was copied"; return false; }
        put(data, at, joint->second);
      }
      relocs.insert(at);
    }
  }
  unsigned shown = 0, hidden = 0, kept = 0;
  std::set<uint32_t> unhooked;   // original objects whose pointer is overwritten below
  for (const auto& [ja, jb] : pairs) {
    if (a.get(ja + 4) & kBehaviourJoint) continue;
    const auto m = mesh_of.find(ja);
    if (m == mesh_of.end()) { ++kept; continue; }
    if (jb) {
      // Opaque/translucent draw masks and other render flags determine which
      // branches HSD traverses. Keeping the original masks drew scenery the
      // skin deliberately excluded, producing a mixture of both stages online.
      // HIDDEN, transform flags and every behavior flag remain the original's.
      const uint32_t draw = (b.get(jb + 4) | (folded.count(ja) ? b.get(folded.at(ja) + 4) : 0u)) & kDrawFlags;
      put(data, ja + 4, (a.get(ja + 4) & ~kDrawFlags) | draw);
    }
    if (a.pointers.count(ja + 16)) unhooked.insert(a.get(ja + 16));
    if (m->second == UINT32_MAX) {
      put(data, ja + 16, 0); relocs.erase(ja + 16); ++hidden;
    } else {
      put(data, ja + 16, moved.at(m->second)); relocs.insert(ja + 16); ++shown;
    }
  }
  for (const auto& [ja, branch] : scenery) { put(data, ja + 12, moved.at(branch)); relocs.insert(ja + 12); }
  // Models taken whole: the original's entry points at the skin's model (its pointer slots); the
  // entry's other words stay the original's.
  std::set<uint32_t> whole_models;
  for (const auto& [i, pb] : whole_from) {
    const uint32_t pa = a.get(ha + 8) + i * 52;
    for (uint32_t k = 0; k < 52; k += 4) {
      if (a.pointers.count(pa + k)) unhooked.insert(a.get(pa + k));
      if (b.pointers.count(pb + k)) { put(data, pa + k, moved.at(b.get(pb + k))); relocs.insert(pa + k); }
      else if (a.pointers.count(pa + k)) { put(data, pa + k, 0); relocs.erase(pa + k); }
    }
    whole_models.insert(i);
  }
  // Every original object that lost its pointer keeps one, in a table nothing reads: the archive's
  // object bounds (each object ends where the next pointed-to one starts) then stay the original's,
  // and the gameplay tables beside an unhooked model are measured as before.
  // The table's first word points at the table itself: an object ends where the next pointed-to one
  // starts, so without it the last copied object would seem to run on into the table, and added
  // scenery would seem to reach the original objects listed there.
  if (!unhooked.empty()) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    const size_t table = data.size();
    data.resize(table + 4, 0);
    put(data, table, (uint32_t)table);
    relocs.insert((uint32_t)table);
    for (uint32_t target : unhooked) {
      const size_t at = data.size();
      data.resize(at + 4, 0);
      put(data, at, target);
      relocs.insert((uint32_t)at);
    }
    data.resize((data.size() + 31) & ~size_t(31), 0);
  }

  // 5. Keep the original's symbols (their data offsets stay in place). The generated symbol
  //    adds a draw mask without modifying any joint, animation or callback in a hidden piece.
  const uint32_t np = word(clean.data() + 12);
  const uint32_t ne = word(clean.data() + 16);
  const size_t old_tables = 32ull + a.size + size_t(word(clean.data() + 8)) * 4;
  const size_t hidden_at = data.size();
  if (!hidden_models.empty()) {
    data.resize(hidden_at + kModelLimit, 0);
    for (uint32_t i : hidden_models) data[hidden_at + i] = 1;
  }
  std::vector<uint8_t> file(32, 0);
  std::copy(clean.begin() + 16, clean.begin() + 32, file.begin() + 16);
  file.insert(file.end(), data.begin(), data.end());
  for (uint32_t r : relocs) { file.resize(file.size() + 4); put(file, file.size() - 4, r); }
  const auto external = clean.begin() + old_tables + np * 8;
  file.insert(file.end(), clean.begin() + old_tables, external);
  if (!hidden_models.empty()) {
    const size_t entry = file.size();
    file.resize(entry + 8);
    put(file, entry, uint32_t(hidden_at));
    put(file, entry + 4, uint32_t(clean.end() - (external + ne * 8)));
  }
  file.insert(file.end(), external, clean.end());
  if (!hidden_models.empty())
    file.insert(file.end(), std::begin(kHiddenModelsSymbol), std::end(kHiddenModelsSymbol));
  put(file, 0, uint32_t(file.size()));
  put(file, 4, uint32_t(data.size()));
  put(file, 8, uint32_t(relocs.size()));
  put(file, 12, np + !hidden_models.empty());

  // 6. The proof: the grafted file must match the original in every gameplay respect.
  std::string why;
  if (!matches(clean, file, &why, whole_models)) { *note = "the grafted stage did not match the original's gameplay: " + why; return false; }
  // How much of the skin's look made it: its meshes that found a place, of all it has.
  std::set<uint32_t> used, all;
  for (const auto& [ja, m] : mesh_of) if (m != UINT32_MAX) used.insert(m);
  // A piece that is not drawn (hidden_models) keeps the original's model, so the skin's meshes
  // under it (the original's, put back by restore_missing_models) are not counted as left out.
  std::set<uint32_t> undrawn_joints;
  for (uint32_t i : hidden_models) {
    const uint32_t pb = b.get(hb + 8) + i * 52;
    if (i < skin_count && b.pointers.count(pb)) tree(b, b.get(pb), undrawn_joints, 0);
  }
  for (uint32_t j : b.joint_offsets)
    if (!undrawn_joints.count(j) && !(b.get(j + 4) & kBehaviourJoint) && b.pointers.count(j + 16))
      all.insert(b.get(j + 16));
  for (const auto* joints : {&whole_joints, &scenery_joints})   // models taken whole and added scenery draw every mesh they have
    for (uint32_t j : *joints)
      if (moved.count(j) && b.joint_offsets.count(j) && !(b.get(j + 4) & kBehaviourJoint) && b.pointers.count(j + 16)) used.insert(b.get(j + 16));
  for (auto it = used.begin(); it != used.end();) {
    if (!all.count(*it)) it = used.erase(it);
    else ++it;
  }
  // Gameplay equivalence alone cannot establish that this is a usable skin.
  // Dropping unmatched geometry produced invisible floors/scenery online. Keep
  // the standard stage when this conversion cannot retain every skin mesh.
  // Offline the caller still serves the original, unconverted skin.
  if (used.size() != all.size() && host::test_env::getenv("MELEE_GRAFT_DEBUG")) {
    // Which skin meshes found no place, by the skin model that holds them (hidden test runs only).
    std::map<uint32_t, uint32_t> model_of;
    for (uint32_t i = 0; i < skin_count; ++i) {
      const uint32_t pb = b.get(hb + 8) + i * 52;
      if (!b.pointers.count(pb)) continue;
      std::set<uint32_t> joints;
      tree(b, b.get(pb), joints, 0);
      for (uint32_t j : joints) model_of.emplace(j, i);
    }
    for (uint32_t j : b.joint_offsets) {
      if ((b.get(j + 4) & kBehaviourJoint) || !b.pointers.count(j + 16) || used.count(b.get(j + 16))) continue;
      const auto m = model_of.find(j);
      std::fprintf(stderr, "graft: skin mesh at joint %u (model %d, flags %08X) %s\n", j,
                   m == model_of.end() ? -1 : (int)m->second, b.get(j + 4),
                   paired_b.count(j) ? "paired, but its mesh reaches something not copied" : "has no original joint to sit on");
    }
  }
  if (used.size() != all.size()) {
    *note = "incomplete visual conversion (" + std::to_string(used.size()) + " of the skin's " +
            std::to_string(all.size()) + " meshes retained); using the standard stage online";
    return false;
  }
  *out = std::move(file);
  *note = std::to_string(shown) + " joints show the skin, " + std::to_string(hidden) + " the skin removed, " +
          std::to_string(kept) + " keep the original mesh; " + std::to_string(used.size()) + " of the skin's " +
          std::to_string(all.size()) + " meshes drawn";
  if (!scenery_joints.empty()) *note += "; " + std::to_string(scenery_joints.size()) + " joints of added scenery";
  if (!whole_models.empty()) {
    *note += "; the skin's own model";
    for (uint32_t i : whole_models) *note += " " + std::to_string(i);
    *note += " drawn whole";
  }
  return true;
}

// The pieces a file marks as not drawn (the kHiddenModelsSymbol table), below `count`.
inline std::set<uint32_t> hidden_models(const Archive& z, uint32_t count = kModelLimit) {
  std::set<uint32_t> out;
  const auto it = z.roots.find(kHiddenModelsSymbol);
  if (it == z.roots.end() || !z.bounds(it->second, kModelLimit)) return out;
  for (uint32_t i = 0; i < kModelLimit && i < count; ++i)
    if (z.bytes[32ull + it->second + i]) out.insert(i);
  return out;
}

// The slots of each reference to another file in a parsed archive, one chain per entry of its
// extern table (in the table's order): from the entry's slot, each slot holds the next one's offset,
// and 0xFFFFFFFF ends the chain. The game's loader writes NULL into every slot of every chain
// (lbArchive_InitializeDAT, HSD_ArchiveLocateExtern), so a copy of one holds 0. False: a chain leaves
// the data block, is not word aligned, or runs into a slot already seen.
inline bool extern_chains(const std::vector<uint8_t>& bytes, const Archive& z,
                          std::vector<std::vector<uint32_t>>* chains) {
  chains->clear();
  const uint64_t nr = word(bytes.data() + 8), np = word(bytes.data() + 12), ne = word(bytes.data() + 16);
  const uint64_t table = 32ull + z.size + nr * 4;
  std::set<uint32_t> seen;
  for (uint64_t i = np; i < np + ne; ++i) {
    std::vector<uint32_t> slots;
    for (uint32_t slot = word(bytes.data() + table + i * 8); slot != 0xFFFFFFFFu; slot = z.get(slot)) {
      if ((slot & 3) || !z.bounds(slot, 4) || !seen.insert(slot).second) return false;
      slots.push_back(slot);
    }
    chains->push_back(std::move(slots));
  }
  return true;
}

// A skin whose map lists a piece without the model the original has, or lists fewer pieces than
// the original. The stage's code makes its pieces by number and drives their joints, animations and
// collision links (Stadium's screen at match start, Battlefield's backgrounds in the middle of a
// match), so a piece with no model stopped the game (0.1.1). The skin is served as installed, its
// own collision, parameters and look included, with the original's model entry put back for each
// such piece: everything the entry reaches is copied from the original after the skin's data, and
// the piece is marked in kHiddenModelsSymbol, which tells the game not to draw it (ground.c,
// grdisplay.c). The stage's code then finds every piece it asks for, as on the disc.
// A slot that names data in another file (extern_chains) is NULL once the game has loaded the file:
// every copied one holds 0, as the game would have it, and a slot of the skin's that is written over
// leaves its chain. The table of pieces not drawn is always made here, fresh, in space added after
// the skin's data: one of that name the installed file carries is never written to and never kept
// (its root is left out), so it can change neither the skin's data nor what the game draws.
// The copy lives at new addresses, and the game finds some of a piece's objects by their address:
// every pointer of the original's into what is copied, from outside it, is accounted for by how the
// game reads the place it sits in (step 1b), and the tables the game searches by address get entries
// for the copy (step 2b). A reference no rule covers refuses the piece, with the place named.
// `out` stays empty when nothing is missing and the file carries no such table. False: the original's
// piece cannot be copied faithfully (it reaches the gameplay tables, is named from a place no rule
// covers, or a joint of it is named by address across the copy's edge; port_stage_putback_real lists
// the retail pieces refused). `inbound`, when given, counts the original's references into the copy by
// the rule that covers them.
inline bool restore_missing_models(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& skin,
                                   std::vector<uint8_t>* out, std::string* note,
                                   std::set<uint32_t>* undrawn = nullptr,
                                   std::map<std::string, size_t>* inbound = nullptr) {
  using namespace graft_detail;
  out->clear();
  if (undrawn) undrawn->clear();
  if (inbound) inbound->clear();
  Archive a{clean}, b{skin};
  if (!a.parse()) { *note = "the original stage file is not one this reads"; return false; }
  if (!b.parse()) { *note = "the skin's stage tables are malformed or unsupported"; return false; }
  std::vector<std::vector<uint32_t>> chains_a, chains_b;
  if (!extern_chains(clean, a, &chains_a)) { *note = "the original's references to other files do not read"; return false; }
  if (!extern_chains(skin, b, &chains_b)) { *note = "the skin's references to other files do not read"; return false; }
  std::set<uint32_t> cleared_a, cleared_b;   // every slot of a reference: NULL once loaded
  for (const auto& chain : chains_a) cleared_a.insert(chain.begin(), chain.end());
  for (const auto& chain : chains_b) cleared_b.insert(chain.begin(), chain.end());
  const auto pointer_a = [&](uint32_t at) { return a.pointers.count(at) && !cleared_a.count(at); };
  const auto pointer_b = [&](uint32_t at) { return b.pointers.count(at) && !cleared_b.count(at); };
  const uint32_t ha = a.roots.at("map_head"), hb = b.roots.at("map_head");
  const uint32_t ma = a.get(ha + 8), mb = b.get(hb + 8);
  const uint32_t na = a.get(ha + 12), nb = b.get(hb + 12);
  // `taken`: entries given the original's words. `hidden`: those with a model, not drawn. An entry
  // past the skin's shorter list is taken even with no model of its own: the game asks the stage's
  // first file for the count (Ground_GetStageGObj), and Stadium's transformation pieces, listed
  // without a model in GrPs.dat, come from the form's own file only when GrPs.dat lists them.
  std::set<uint32_t> taken, hidden;
  for (uint32_t i = 0; i < na; ++i) {
    const bool modelled = pointer_a(ma + i * 52);
    if (i >= nb || (modelled && !pointer_b(mb + i * 52))) {
      taken.insert(i);
      if (modelled) hidden.insert(i);
    }
  }
  const bool carried_table = b.roots.count(kHiddenModelsSymbol) != 0;
  if (taken.empty() && !carried_table) { *note = "every piece has its model"; return true; }

  // 1. What the original's entries reach. An image descriptor the skin also names is the skin's:
  //    Stadium's code finds its screen's texture by the address of the descriptor it looks up by
  //    name in the file (grStadium_801D1290, grStadium_801D3138). A slot of a reference is not
  //    followed: it is NULL once loaded.
  std::map<uint32_t, std::vector<std::string>> names;   // the original's roots by offset
  for (const auto& [name, at] : a.roots) names[at].push_back(name);
  static const std::string kDesc = "_image_desc";
  const std::set<uint32_t> gameplay = {ha, a.roots.at("coll_data"), a.roots.at("grGroundParam")};
  std::map<uint32_t, uint32_t> shared;   // original object -> the skin's root of the same name
  std::set<uint32_t> copy;
  std::vector<uint32_t> pending;
  for (uint32_t i : taken)
    for (uint32_t k = 0; k < 52; k += 4)
      if (pointer_a(ma + i * 52 + k)) pending.push_back(a.get(ma + i * 52 + k));
  while (!pending.empty()) {
    const uint32_t at = pending.back(); pending.pop_back();
    if (copy.count(at) || shared.count(at)) continue;
    if (at >= a.size || gameplay.count(at)) { *note = "the original's piece reaches the stage's gameplay tables"; return false; }
    const auto named = names.find(at);
    if (named != names.end()) {
      for (const auto& name : named->second)
        if (name.size() > kDesc.size() && name.compare(name.size() - kDesc.size(), kDesc.size(), kDesc) == 0 &&
            b.roots.count(name)) {
          shared[at] = b.roots.at(name);
          break;
        }
      if (shared.count(at)) continue;
    }
    const uint32_t n = a.extent(at);
    if (!n) { *note = "the original's piece holds an object this does not read"; return false; }
    copy.insert(at);
    if (copy.size() > 200000) { *note = "the original's piece is too large to copy"; return false; }
    for (auto p = a.pointers.lower_bound(at); p != a.pointers.end() && *p < uint64_t(at) + n; ++p)
      if (!cleared_a.count(*p)) pending.push_back(a.get(*p));
  }

  // 1b. The original's references into what is copied, from outside it (a pointer into a copied
  //     object from one that is not, or a root naming one). The game searches stage data by address
  //     only through four tables of map_head (the decompilation's readers):
  //       +0x00 stage points, 12-byte entries {joint, pairs, pair count} searched for the piece's root
  //             joint (Ground_801C34AC, Ground_801C36F4);
  //       +0x18 light overrides, 8-byte entries {light description, flag bits} searched for each
  //             LightList.desc of the piece's light list (Ground_801C20E0); the count at +0x1C is read
  //             in those entries, and every retail file's is twice the entries written, so the search
  //             runs on into the tables after it, on the disc too;
  //       +0x20 light animation loop flags, 8-byte entries {light animation, flag} searched for each
  //             LightList.anims[0] (Ground_801C43C4, which stops the game on a miss);
  //       +0x28 materials given the shadow flag at load, 4-byte pointers (grDatFiles_801C6228).
  //     Each entry there that names a copied object gets one for the copy (2b). The spline table at
  //     +0x10 is read by index (Ground_801C247C), model entries by number, and everything else is
  //     reached by following pointers (another piece's model, an entry's camera, lights or fog, a root's
  //     tree), so the copy, reached through its own pointers, is what the original's piece is to them.
  //     By name the stage code looks up its tables (never part of a piece) and a few images: an image
  //     description the skin names is the skin's (shared above), and Fountain of Dreams' reflection
  //     finds three images by name in pieces 2 and 3 (grizumi.c), drawing nothing of a piece not drawn.
  //     Anything else into the copy refuses the piece, naming the place.
  const auto object_at = [&](uint32_t at) {   // the object holding `at`
    const auto it = a.starts.upper_bound(at);
    return it == a.starts.begin() ? 0u : *std::prev(it);
  };
  std::set<uint32_t> light_descs, light_anims;   // the keys the game looks up in +0x18 and +0x20
  for (uint32_t i = 0; i < na; ++i) {
    const uint32_t slot = ma + i * 52 + 0x18;
    if (!pointer_a(slot)) continue;
    for (uint32_t s = a.get(slot), k = 0; k < 256 && a.bounds(s, 4) && pointer_a(s); s += 4, ++k) {
      const uint32_t list = a.get(s);
      if (pointer_a(list)) light_descs.insert(a.get(list));
      if (a.bounds(list, 8) && pointer_a(list + 4) && pointer_a(a.get(list + 4))) light_anims.insert(a.get(a.get(list + 4)));
    }
  }
  // Joints are found by address too: the game keeps every loaded joint in a table by its
  // description's address (jobj.c JObjLoadJointSub, HSD_IDInsertToTable) and looks one up there for
  // an animation's object, whose path and place a joint follows (aobj.c HSD_AObjLoadDesc, jobj.c
  // JObjUpdateFunc; Mute City's pieces 36 and 37 ride on joints of piece 30), an instance's child
  // (jobj.c HSD_JObjResolveRefs), an envelope weight or a skin's joint (pobj.c) and a reference
  // (robj.c). A copied joint is loaded only with its piece's copied tree. So the copy may name a joint
  // by its address only in a tree that is copied too, and nothing outside it the game can reach may
  // name a joint of a copied tree; either refuses the piece. The trees are those of the model entries
  // (child and next, an instance's child not loaded: jobj.c JObjLoad) and of a root the stage code
  // loads by name.
  constexpr uint32_t kLookedUpTree = 0xFFFFFFFFu;
  std::map<uint32_t, uint32_t> tree_of;   // joint -> the model entry whose tree holds it
  const auto walk_tree = [&](uint32_t root, uint32_t owner) {
    std::vector<uint32_t> todo{root};
    while (!todo.empty() && tree_of.size() < 65536) {
      const uint32_t j = todo.back(); todo.pop_back();
      if (!a.bounds(j, 64) || !tree_of.emplace(j, owner).second) continue;
      if (pointer_a(j + 8) && !(a.get(j + 4) & 0x1000)) todo.push_back(a.get(j + 8));   // JOBJ_INSTANCE
      if (pointer_a(j + 12)) todo.push_back(a.get(j + 12));
    }
  };
  for (uint32_t i = 0; i < na; ++i)
    if (pointer_a(ma + i * 52)) walk_tree(a.get(ma + i * 52), i);
  if (const auto star = a.roots.find("GrdIzumiStar_TopN_joint"); star != a.roots.end()) walk_tree(star->second, kLookedUpTree);
  const auto tree_name = [&](uint32_t owner) {
    return owner == kLookedUpTree ? std::string("the tree the stage code loads by name") : "piece " + std::to_string(owner);
  };
  std::map<std::string, size_t> census;
  for (const uint32_t at : copy)
    for (auto p = a.pointers.lower_bound(at); p != a.pointers.end() && *p < uint64_t(at) + a.extent(at); ++p) {
      if (cleared_a.count(*p)) continue;
      const auto joint = tree_of.find(a.get(*p));
      if (joint == tree_of.end()) continue;
      if (joint->second == kLookedUpTree || !taken.count(joint->second)) {
        *note = "the original's piece names joint 0x" + hex(joint->first) + " of " + tree_name(joint->second) +
                " by its address at 0x" + hex(*p) + ", and the game finds a loaded joint by its address there, which a copy cannot give";
        return false;
      }
      const bool link = tree_of.count(at) && (*p - at == 12 || (*p - at == 8 && !(a.get(at + 4) & 0x1000)));
      if (!link) ++census["a joint named by its address inside the copied trees (the copy's own, found loaded)"];
    }

  struct AddressTable { uint32_t field, stride, at, count; };
  std::vector<AddressTable> tables;
  static constexpr std::pair<uint32_t, uint32_t> kTables[] = {{0x00, 12}, {0x10, 4}, {0x18, 8}, {0x20, 8}, {0x28, 4}};
  for (const auto& [field, stride] : kTables) {   // a pointer may name offset 0 (Big Blue's points do)
    if (!pointer_a(ha + field) || cleared_a.count(ha + field + 4)) continue;
    const uint32_t at = a.get(ha + field), count = a.get(ha + field + 4);
    if (!count) continue;
    if (count > 65536 || !a.bounds(at, uint64_t(count) * stride)) {
      *note = "the original's map_head table at +0x" + hex(field) + " runs past its data";
      return false;
    }
    tables.push_back({field, stride, at, count});
  }
  std::map<uint32_t, std::vector<uint32_t>> keyed;   // map_head field -> the original's entries to add for the copy
  // The names the game looks up in a stage file (HSD_ArchiveGetPublicAddress in src/melee/gr): its
  // tables, which a piece never holds, and images, which it may.
  static const std::set<std::string> kLookedUp = {
      "itemdata", "ALDYakuAll", "map_ptcl", "map_texg", "yakumono_param", "map_plit", "quake_model_set",
      "dynamicsdata_flag3", "dynamicsdata_flag4", "dynamicsdata_flag6", "dynamicsdata_shipflag",
      "SIS_GrHomerunData", "SIS_GrPStadiumData", "SIS_GrCorneriaData", "GrdIzumiStar_TopN_joint"};
  static const std::set<std::string> kFountainImages = {
      "GrdIzumiKyoumen1_CMPR_image", "GrdIzumiShrine1_CMPR_image", "GrdIzumiStar1_CMPR_image"};
  static const std::set<std::string> kLookedUpImages = {
      "GrdIzumi_cd_wt_GrdIzumiDummy1_1_image_desc", "GrdPStadiumBG_OVDummy_mat6962_GrdPStadiumDummy_0_image_desc"};
  // What the game can read: from those names, every pointer followed, but in map_head only the model
  // list, the splines and the stage points' pairs (the other tables' entries are keys it compares an
  // address with, or materials it sets a flag in, and are not followed).
  std::set<uint32_t> reachable;   // filled on first use
  const auto reached = [&](uint32_t object) {
    if (reachable.empty()) {
      std::vector<uint32_t> todo;
      for (const auto& [name, at] : a.roots)
        if (gameplay.count(at) || kLookedUp.count(name) || kFountainImages.count(name) || kLookedUpImages.count(name))
          todo.push_back(at);
      reachable.insert(ha);
      for (uint32_t k : {0x08u, 0x10u}) if (pointer_a(ha + k)) todo.push_back(a.get(ha + k));
      for (const AddressTable& table : tables)
        if (table.field == 0x00)
          for (uint32_t i = 0; i < table.count; ++i)
            if (pointer_a(table.at + i * 12 + 4)) todo.push_back(a.get(table.at + i * 12 + 4));
      while (!todo.empty()) {
        const uint32_t at = todo.back(); todo.pop_back();
        if (at >= a.size || !reachable.insert(at).second) continue;
        for (auto p = a.pointers.lower_bound(at); p != a.pointers.end() && *p < uint64_t(at) + a.extent(at); ++p)
          if (!cleared_a.count(*p)) todo.push_back(a.get(*p));
      }
    }
    return reachable.count(object) != 0;
  };
  for (const uint32_t r : a.pointers) {
    if (cleared_a.count(r) || !copy.count(a.get(r)) || copy.count(object_at(r))) continue;
    const uint32_t t = a.get(r);
    std::string rule, refused;
    if (r >= ma && r < ma + uint64_t(na) * 52) {
      rule = taken.count((r - ma) / 52) ? "the piece's own model entry, written for the copy"
                                        : "another model entry, the skin's own";
    } else if (r >= ha && r < ha + 48) {
      refused = "map_head +0x" + hex(r - ha);
    } else {
      for (const AddressTable& table : tables) {
        if (r < table.at || r >= table.at + uint64_t(table.count) * table.stride) continue;
        const uint32_t off = (r - table.at) % table.stride, entry = r - off;
        std::string part;
        if (table.field == 0x00) {
          if (off) refused = "a stage point's pairs (map_head +0x00 table)";
          else { part = "stage points, added for the copy"; keyed[0x00].push_back(entry); }
        } else if (table.field == 0x10) {
          part = "spline table, read by index";
        } else if (table.field == 0x18) {
          const bool key_is_light = pointer_a(entry) && light_descs.count(a.get(entry)) && copy.count(a.get(entry));
          if (off == 0 && key_is_light) {
            if (pointer_a(entry + 4)) refused = "a light override whose flag word is a pointer";
            else { part = "light overrides, added for the copy"; keyed[0x18].push_back(entry); }
          } else if (off && key_is_light) {
            refused = "a light override whose flag word is a pointer";
          } else {
            part = off ? "light override search, the flag word of an entry no light matches"
                       : "light override search, a key that is no light description";
          }
        } else if (table.field == 0x20) {
          if (off || pointer_a(entry + 4)) refused = "a light animation loop flag that is a pointer";
          else { part = "light animation loop flags, added for the copy"; keyed[0x20].push_back(entry); }
        } else {
          part = "materials given the shadow flag, added for the copy";
          keyed[0x28].push_back(entry);
        }
        if (!part.empty()) rule += (rule.empty() ? "" : " + ") + part;
      }
      if (rule.empty() && refused.empty()) {
        const auto joint = tree_of.find(t);
        if (!reached(object_at(r))) {
          rule = "an object the game never reads (nothing it looks up leads to it)";
        } else if (joint != tree_of.end() && joint->second != kLookedUpTree && taken.count(joint->second)) {
          *note = "joint 0x" + hex(t) + " of the original's piece " + std::to_string(joint->second) +
                  " is named by its address from 0x" + hex(r) + ", outside the piece, and the game finds a loaded joint by its address there, which a copy cannot give";
          return false;
        } else {
          rule = "followed by pointer: another piece's model, an entry's camera, lights or fog, or a root's tree";
        }
      }
    }
    if (!refused.empty()) {
      *note = "the original's piece is named from " + refused + " at 0x" + hex(r) + ", which no rule covers";
      return false;
    }
    ++census[rule];
  }
  for (const auto& [at, list] : names) {
    if (!copy.count(at)) continue;
    for (const auto& name : list) {
      if (kLookedUp.count(name)) {
        *note = "the original's piece holds " + name + ", which the stage code looks up by name";
        return false;
      }
      ++census[kFountainImages.count(name) ? "a name Fountain of Dreams' reflection looks up"
               : name.size() > kDesc.size() && name.compare(name.size() - kDesc.size(), kDesc.size(), kDesc) == 0
                   ? "an image description's name the skin does not have, given to the copy"
                   : "a name the stage code does not look up"];
    }
  }

  // 2. The copies after the skin's data: contiguous runs stay together, each at its position modulo
  //    32 (texture data must stay 32-byte aligned). Their slots of references hold 0.
  std::vector<uint8_t> data(skin.begin() + 32, skin.begin() + 32 + b.size);
  std::map<uint32_t, uint32_t> moved;   // original offset -> new offset
  for (auto it = copy.begin(); it != copy.end();) {
    const uint32_t run_start = *it;
    uint32_t run_end = run_start + a.extent(run_start);
    auto jt = std::next(it);
    while (jt != copy.end() && *jt == run_end) { run_end += a.extent(*jt); ++jt; }
    const size_t base = ((data.size() + 31) & ~size_t(31)) + (run_start & 31);
    data.resize(base, 0);
    data.insert(data.end(), clean.begin() + 32 + run_start, clean.begin() + 32 + run_end);
    for (auto c = cleared_a.lower_bound(run_start); c != cleared_a.end() && *c < run_end; ++c)
      put(data, base + (*c - run_start), 0);
    for (auto kt = it; kt != jt; ++kt) moved[*kt] = uint32_t(base + (*kt - run_start));
    it = jt;
  }
  std::set<uint32_t> relocs(b.pointers.begin(), b.pointers.end());
  const auto target = [&](uint32_t to, uint32_t* where) {
    if (const auto m = moved.find(to); m != moved.end()) { *where = m->second; return true; }
    if (const auto s = shared.find(to); s != shared.end()) { *where = s->second; return true; }
    return false;
  };
  for (const auto& [from, to] : moved) {
    const uint32_t n = a.extent(from);
    for (auto p = a.pointers.lower_bound(from); p != a.pointers.end() && *p < uint64_t(from) + n; ++p) {
      if (cleared_a.count(*p)) continue;
      uint32_t where = 0;
      if (!target(a.get(*p), &where)) { *note = "the original's piece points outside what was copied"; return false; }
      put(data, to + (*p - from), where);
      relocs.insert(to + (*p - from));
    }
  }

  std::set<uint32_t> unhooked;   // the skin's objects whose pointer is replaced below
  std::set<uint32_t> overwritten;   // the skin's own words written over
  // 2b. The tables the game searches by address (1b): each in a new place, the skin's entries as
  //     installed (the bytes its search reads, so the skin's own lookups find what they found) and
  //     after them, in the original's order, one for each of the original's entries that names a
  //     copied object, naming the copy. A stage point's pairs are copied with it.
  for (const auto& [field, entries] : keyed) {
    const uint32_t stride = field == 0x00 ? 12 : field == 0x28 ? 4 : 8;
    const bool has_table = pointer_b(hb + field);
    const uint32_t tb = has_table ? b.get(hb + field) : 0;
    const uint32_t nb_t = has_table && !cleared_b.count(hb + field + 4) ? b.get(hb + field + 4) : 0;
    if (nb_t > 65536 || !b.bounds(tb, uint64_t(nb_t) * stride)) { *note = "the skin's stage tables are malformed or unsupported"; return false; }
    struct Row { uint32_t words[3]; bool pointer[3]; };
    std::vector<Row> rows;
    for (const uint32_t e : entries) {
      Row row{{moved.at(a.get(e)), 0, 0}, {true, false, false}};
      if (field == 0x00) {
        const uint32_t pairs = a.get(e + 4), n = a.get(e + 8);   // pairs at offset 0 are Big Blue's
        row.words[2] = n;
        if (pointer_a(e + 4)) {
          if (n > 65536 || !a.bounds(pairs, uint64_t(n) * 4)) { *note = "the original's stage points run past its data"; return false; }
          const auto inside = a.pointers.lower_bound(pairs);
          if (inside != a.pointers.end() && *inside < uint64_t(pairs) + uint64_t(n) * 4) {
            *note = "the original's stage point pairs hold a pointer";
            return false;
          }
          data.resize((data.size() + 3) & ~size_t(3), 0);
          row.words[1] = uint32_t(data.size());
          row.pointer[1] = true;
          data.insert(data.end(), clean.begin() + 32 + pairs, clean.begin() + 32 + pairs + size_t(n) * 4);
        }
      } else if (stride == 8) {
        row.words[1] = cleared_a.count(e + 4) ? 0 : a.get(e + 4);
      }
      rows.push_back(row);
    }
    data.resize((data.size() + 31) & ~size_t(31), 0);
    const uint32_t table = uint32_t(data.size());
    data.resize(table + (size_t(nb_t) + rows.size()) * stride, 0);
    for (uint32_t k = 0; k < nb_t * stride; k += 4) {
      if (cleared_b.count(tb + k)) continue;   // 0: NULL once loaded
      put(data, table + k, b.get(tb + k));
      if (b.pointers.count(tb + k)) relocs.insert(table + k);
    }
    for (size_t i = 0; i < rows.size(); ++i) {
      const uint32_t at = table + (nb_t + uint32_t(i)) * stride;
      for (uint32_t w = 0; w < stride / 4; ++w) {
        put(data, at + w * 4, rows[i].words[w]);
        if (rows[i].pointer[w]) relocs.insert(at + w * 4);
      }
    }
    if (has_table) unhooked.insert(tb);
    put(data, hb + field, table);
    relocs.insert(hb + field);
    put(data, hb + field + 4, nb_t + uint32_t(rows.size()));
    overwritten.insert(hb + field);
    overwritten.insert(hb + field + 4);
  }

  // 3. The model list: the skin's, grown to the original's length when it is shorter, with the
  //    original's words in each taken entry.
  uint32_t models = mb;
  if (nb < na) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    models = uint32_t(data.size());
    data.resize(models + size_t(na) * 52, 0);
    for (uint32_t i = 0; i < nb; ++i)
      for (uint32_t k = 0; k < 52; k += 4) {
        const uint32_t from = mb + i * 52 + k;
        if (cleared_b.count(from)) continue;   // 0: NULL once loaded, as the skin's own list has it
        put(data, models + i * 52 + k, b.get(from));
        if (b.pointers.count(from)) relocs.insert(models + i * 52 + k);
      }
    unhooked.insert(mb);
    put(data, hb + 8, models);   // map_head +8 is a pointer already (Archive::parse)
    put(data, hb + 12, na);
    overwritten.insert(hb + 8);
    overwritten.insert(hb + 12);
  }
  for (uint32_t i : taken)
    for (uint32_t k = 0; k < 52; k += 4) {
      const uint32_t from = ma + i * 52 + k, to = models + i * 52 + k;
      if (to < b.size) overwritten.insert(to);
      if (relocs.erase(to)) unhooked.insert(b.get(mb + i * 52 + k));
      if (cleared_a.count(from)) { put(data, to, 0); continue; }
      if (!a.pointers.count(from)) { put(data, to, a.get(from)); continue; }
      uint32_t where = 0;
      if (!target(a.get(from), &where)) { *note = "the original's piece points outside what was copied"; return false; }
      put(data, to, where);
      relocs.insert(to);
    }
  // Each skin object that lost its pointer keeps one, in a table nothing reads, so the bounds of the
  // skin's objects (each ends where the next pointed-to one starts) stay as installed. Its first
  // word points at itself, as graft_visuals' table does.
  if (!unhooked.empty()) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    const size_t table = data.size();
    data.resize(table + 4 + unhooked.size() * 4, 0);
    put(data, table, uint32_t(table));
    relocs.insert(uint32_t(table));
    size_t at = table + 4;
    for (uint32_t t : unhooked) { put(data, at, t); relocs.insert(uint32_t(at)); at += 4; }
  }

  // 4. The table of pieces not drawn, made here.
  std::vector<std::pair<uint32_t, std::string>> added;   // new roots: offset, name
  uint32_t mask = 0;
  if (!hidden.empty()) {
    data.resize((data.size() + 31) & ~size_t(31), 0);
    mask = uint32_t(data.size());
    data.resize(mask + kModelLimit, 0);
    for (uint32_t i : hidden) data[mask + i] = 1;
    added.emplace_back(mask, kHiddenModelsSymbol);
  }

  // 5. The skin's references around the words written above: a slot that now holds a pointer or a
  //    count leaves its chain (the loader would write NULL over it), and a chain left with no slot
  //    gets one in added space. The other chains stay as installed.
  std::vector<uint32_t> heads;   // each extern entry's first slot
  for (const auto& chain : chains_b) {
    std::vector<uint32_t> kept;
    for (uint32_t s : chain) if (!overwritten.count(s)) kept.push_back(s);
    if (kept.size() != chain.size()) {
      if (kept.empty()) {
        data.resize((data.size() + 3) & ~size_t(3), 0);
        kept.push_back(uint32_t(data.size()));
        data.resize(data.size() + 4, 0);
      }
      for (size_t j = 0; j < kept.size(); ++j) put(data, kept[j], j + 1 < kept.size() ? kept[j + 1] : 0xFFFFFFFFu);
    }
    heads.push_back(kept.front());
  }
  data.resize((data.size() + 31) & ~size_t(31), 0);
  // The original's names for what was copied that the skin no longer has: stage code that asks the
  // file for one by name finds the piece's own.
  for (const auto& [at, list] : names) {
    const auto m = moved.find(at);
    if (m == moved.end()) continue;
    for (const auto& name : list)
      if (!b.roots.count(name) && name != kHiddenModelsSymbol) added.emplace_back(m->second, name);
  }

  // 6. The archive: data, relocations, the skin's roots (but a table of pieces not drawn it carries)
  //    and the added ones, its references from their chains' first slots, its strings and the added
  //    names.
  const uint32_t np = word(skin.data() + 12), ne = word(skin.data() + 16);
  const size_t roots_at = 32ull + b.size + size_t(word(skin.data() + 8)) * 4;
  const size_t externs_at = roots_at + size_t(np) * 8, strings_at = externs_at + size_t(ne) * 8;
  std::vector<uint8_t> file(32, 0);
  std::copy(skin.begin() + 16, skin.begin() + 32, file.begin() + 16);
  file.insert(file.end(), data.begin(), data.end());
  for (uint32_t r : relocs) { file.resize(file.size() + 4); put(file, file.size() - 4, r); }
  uint32_t kept_roots = 0;
  for (uint32_t i = 0; i < np; ++i) {
    const size_t entry = roots_at + size_t(i) * 8;
    const size_t name = strings_at + word(skin.data() + entry + 4);
    const char* text = reinterpret_cast<const char*>(skin.data() + name);
    if (std::string(text, strnlen(text, skin.size() - name)) == kHiddenModelsSymbol) continue;
    file.insert(file.end(), skin.begin() + entry, skin.begin() + entry + 8);
    ++kept_roots;
  }
  std::string strings;
  for (const auto& [at, name] : added) {
    file.resize(file.size() + 8);
    put(file, file.size() - 8, at);
    put(file, file.size() - 4, uint32_t(skin.size() - strings_at + strings.size()));
    strings += name;
    strings.push_back('\0');
  }
  for (uint32_t i = 0; i < ne; ++i) {
    file.resize(file.size() + 8);
    put(file, file.size() - 8, heads[i]);
    put(file, file.size() - 4, word(skin.data() + externs_at + size_t(i) * 8 + 4));
  }
  file.insert(file.end(), skin.begin() + strings_at, skin.end());
  file.insert(file.end(), strings.begin(), strings.end());
  if (file.size() > 64ull * 1024 * 1024) { *note = "the skin with the original's pieces is too large"; return false; }
  put(file, 0, uint32_t(file.size()));
  put(file, 4, uint32_t(data.size()));
  put(file, 8, uint32_t(relocs.size()));
  put(file, 12, kept_roots + uint32_t(added.size()));

  // Read back: the list's length, the table made here and only it, every reference a chain of its
  // own slots that no relocation also claims.
  Archive check{file};
  std::vector<std::vector<uint32_t>> chains;
  bool whole = check.parse() && check.get(check.roots.at("map_head") + 12) == std::max(na, nb) &&
               extern_chains(file, check, &chains) && chains.size() == chains_b.size();
  if (whole) {
    const auto table = check.roots.find(kHiddenModelsSymbol);
    whole = hidden.empty() ? table == check.roots.end()
                           : table != check.roots.end() && table->second == mask && hidden_models(check, na) == hidden;
    for (const auto& chain : chains)
      for (uint32_t s : chain) whole = whole && !check.pointers.count(s);
  }
  if (!whole) { *note = "the skin with the original's pieces does not read back"; return false; }
  *out = std::move(file);
  if (undrawn) *undrawn = hidden;
  if (inbound) *inbound = std::move(census);
  *note = "as installed";
  if (!hidden.empty()) {
    *note += hidden.size() > 1 ? "; pieces" : "; piece";
    for (uint32_t i : hidden) *note += " " + std::to_string(i);
    *note += hidden.size() > 1 ? " keep the original's models, not drawn" : " keeps the original's model, not drawn";
  }
  if (nb < na) *note += "; its list of " + std::to_string(nb) + " pieces filled out to the original's " + std::to_string(na);
  if (carried_table) *note += "; the table of pieces not drawn it carried is not used";
  return true;
}

}  // namespace host::cosmetics::stage_safety
