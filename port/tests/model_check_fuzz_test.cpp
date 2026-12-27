// Fuzz test for `host::model_check::usable()` (host/model_check.h): mutates costume/stage DATs,
// runs the check against a guard-paged buffer, and cross-checks accepted files against `Shadow`
// (independent loader walk) plus served-form / graft stages. Build with `-DMU_TEST_ASAN=ON` for ASan.
//
//   port_model_check_fuzz_test [--real] [--iso <disc>] [--costumes <dir>] [--stages <dir>]
//                              [--seconds <n>] [--seed <n>]
//                              [--forms <disc-dir> <skins-dir>]
//                              [--keep <dir> <n> [--keep-slot PlNsNr.dat]]
// SPDX-License-Identifier: GPL-2.0-or-later
#include "model_check.h"

#include "cosmetic_mods.h"
#include "costume_served_form.h"
#include "gx_texture.h"
#include "host_disc.h"
#include "host_events.h"
#include "host_log.h"
#include "host_memory.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#define MU_TEST_MISSING_DISC
#include "test_fixtures.h"
#undef MU_TEST_MISSING_DISC

// The cosmetic catalog (linked for the later stages) needs these three.
namespace host {
void log(const char*, ...) {}
}  // namespace host

namespace {
namespace fs = std::filesystem;
using host::model_check::Kind;
using test_fixture::Bytes;
using test_fixture::Dat;
using test_fixture::bits;
using test_fixture::get32;
using test_fixture::put16;
using test_fixture::put32;

int failures = 0;
void expect(bool condition, const std::string& message) {
  if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message.c_str()); ++failures; }
}

struct Rng {
  uint64_t state;
  explicit Rng(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
  uint64_t next() {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  uint32_t below(uint32_t n) { return n ? (uint32_t)(next() % n) : 0; }
  bool chance(uint32_t in) { return below(in) == 0; }
};

// ---------------------------------------------------------------------------------------------
// Files made here: a small costume and a small stage with one of everything the check reads.
// ---------------------------------------------------------------------------------------------
// Where the parts of a made file lie (data offsets), for the cases that change one field.
struct Parts {
  uint32_t joint0 = 0, joint1 = 0, joint2 = 0, joint3 = 0;
  uint32_t dobj = 0, mobj = 0, colors = 0, tobj = 0, tobj2 = 0, image = 0, image2 = 0, palette = 0, lod = 0, tev = 0;
  uint32_t pobj = 0, pobj2 = 0, descs = 0, descs2 = 0, list = 0, list2 = 0, envelopes = 0, weights = 0, positions = 0;
  uint32_t matanim_root = 0, matanim_joint = 0, matanim = 0, texanim = 0, animation = 0, track = 0, keys = 0, images = 0;
  uint32_t head = 0, models = 0, points = 0, pairs = 0, camera = 0, light = 0, light_desc = 0, links = 0, animjoint = 0;
  uint32_t collision = 0, spline = 0, shape_pobj = 0, shape_set = 0, shape_list = 0;
};

uint32_t make_joint(Dat& d, uint32_t flags, bool bound = true) {
  const uint32_t j = d.alloc(0x40);
  d.word(j + 4, flags);
  d.real(j + 0x20, 1); d.real(j + 0x24, 1); d.real(j + 0x28, 1);
  if (bound) {
    const uint32_t m = d.alloc(0x30);
    d.real(m, 1); d.real(m + 0x14, 1); d.real(m + 0x28, 1);
    d.ptr(j + 0x38, m);
  }
  return j;
}

// An image descriptor of `format` and its pixels.
uint32_t make_image(Dat& d, uint32_t width, uint32_t height, uint32_t format, uint32_t bytes) {
  const uint32_t pixels = d.alloc(bytes, 32);
  for (uint32_t i = 0; i < bytes; ++i) d.data[pixels + i] = (uint8_t)(i * 7 + format);
  const uint32_t image = d.alloc(0x18);
  d.ptr(image, pixels);
  d.half(image + 4, width); d.half(image + 6, height);
  d.word(image + 8, format);
  return image;
}

// One animation with one track of `type`: two linear keys in 16-bit fixed point with a wait between.
uint32_t make_animation(Dat& d, uint32_t type, Parts* parts = nullptr) {
  const uint32_t keys = d.alloc(8);
  const uint8_t stream[] = {0x12, 0x00, 0x01, 0x05, 0x00, 0x02};   // linear, 2 keys: value, wait 5, value
  std::memcpy(&d.data[keys], stream, sizeof stream);
  const uint32_t track = d.alloc(0x14);
  d.word(track + 4, sizeof stream);
  d.data[track + 0x0C] = (uint8_t)type;
  d.data[track + 0x0D] = 0x28;   // signed 16 bits, 8 fraction bits
  d.data[track + 0x0E] = 0x28;
  d.ptr(track + 0x10, keys);
  const uint32_t animation = d.alloc(0x10);
  d.real(animation + 4, 10);
  d.ptr(animation + 8, track);
  if (parts) { parts->animation = animation; parts->track = track; parts->keys = keys; }
  return animation;
}

// The model both files share: joint 0 (root) -> joint 1 with a display object -> joints 2 and 3.
// The display object has a material with two textures (one color-index with a palette) and two
// meshes: an envelope mesh over joints 2 and 3, and a rigid one with a direct color.
uint32_t make_model(Dat& d, Parts& p) {
  p.joint0 = make_joint(d, 0x2);
  p.joint1 = make_joint(d, 0x4);
  p.joint2 = make_joint(d, 0x1);
  p.joint3 = make_joint(d, 0x1);
  d.ptr(p.joint0 + 0x08, p.joint1);
  d.ptr(p.joint1 + 0x08, p.joint2);
  d.ptr(p.joint2 + 0x0C, p.joint3);

  p.image = make_image(d, 8, 8, 14, 32);          // CMPR
  p.image2 = make_image(d, 8, 8, 9, 64);          // C8
  const uint32_t colors16 = d.alloc(32, 32);
  p.palette = d.alloc(0x10);
  d.ptr(p.palette, colors16);
  d.word(p.palette + 4, 1);
  d.half(p.palette + 0x0C, 16);
  p.lod = d.alloc(0x10);
  d.word(p.lod, 1);
  p.tev = d.alloc(0x20);
  auto texture = [&](uint32_t image, uint32_t id) {
    const uint32_t t = d.alloc(0x5C);
    d.word(t + 8, id); d.word(t + 0x0C, 4 + id);
    d.real(t + 0x1C, 1); d.real(t + 0x20, 1); d.real(t + 0x24, 1);
    d.data[t + 0x3C] = 1; d.data[t + 0x3D] = 1;
    d.word(t + 0x40, 0x00050010);
    d.word(t + 0x48, 1);
    d.ptr(t + 0x4C, image);
    return t;
  };
  p.tobj = texture(p.image, 0);
  p.tobj2 = texture(p.image2, 1);
  d.ptr(p.tobj + 4, p.tobj2);
  d.ptr(p.tobj + 0x54, p.lod);
  d.ptr(p.tobj + 0x58, p.tev);
  d.ptr(p.tobj2 + 0x50, p.palette);

  p.colors = d.alloc(0x14);
  d.real(p.colors + 0x0C, 1); d.real(p.colors + 0x10, 50);
  const uint32_t pixel = d.alloc(12);
  p.mobj = d.alloc(0x18);
  d.word(p.mobj + 4, 0x1C);
  d.ptr(p.mobj + 8, p.tobj);
  d.ptr(p.mobj + 0x0C, p.colors);
  d.ptr(p.mobj + 0x14, pixel);

  // Arrays: four positions, four normals, four texture coordinates (floats).
  p.positions = d.alloc(48, 32);
  const uint32_t normals = d.alloc(48, 32), coords = d.alloc(32, 32);
  for (uint32_t i = 0; i < 12; ++i) { d.real(p.positions + i * 4, (float)i); d.real(normals + i * 4, i % 3 == 2 ? 1.0f : 0.0f); }
  for (uint32_t i = 0; i < 8; ++i) d.real(coords + i * 4, (float)(i & 1));
  auto descriptor = [&](uint32_t at, uint32_t attribute, uint32_t type, uint32_t count, uint32_t format, uint32_t stride, uint32_t array) {
    d.word(at, attribute); d.word(at + 4, type); d.word(at + 8, count); d.word(at + 0x0C, format);
    d.half(at + 0x12, stride);
    if (array != 0xFFFFFFFFu) d.ptr(at + 0x14, array);
  };
  // The envelope mesh: matrix index (direct), position (16-bit index), normal (8-bit), coordinate (16-bit).
  p.descs = d.alloc(0x18 * 5);
  descriptor(p.descs, 0, 1, 0, 0, 0, 0xFFFFFFFFu);
  descriptor(p.descs + 0x18, 9, 3, 1, 4, 12, p.positions);
  descriptor(p.descs + 0x30, 10, 2, 0, 4, 12, normals);
  descriptor(p.descs + 0x48, 13, 3, 1, 4, 8, coords);
  d.word(p.descs + 0x60, 0xFF);
  p.list = d.alloc(32, 32);
  {
    uint8_t* l = &d.data[p.list];
    l[0] = 0x98; l[1] = 0; l[2] = 4;   // a strip of four
    for (uint32_t v = 0; v < 4; ++v) {
      uint8_t* q = l + 3 + v * 6;
      q[0] = (uint8_t)((v & 1) * 3); q[1] = 0; q[2] = (uint8_t)v; q[3] = (uint8_t)v; q[4] = 0; q[5] = (uint8_t)v;
    }
  }
  p.weights = d.alloc(0x18);
  d.ptr(p.weights, p.joint2); d.real(p.weights + 4, 0.5f);
  d.ptr(p.weights + 8, p.joint3); d.real(p.weights + 12, 0.5f);
  const uint32_t single = d.alloc(0x10);
  d.ptr(single, p.joint3); d.real(single + 4, 1.0f);
  p.envelopes = d.alloc(12);
  d.ptr(p.envelopes, p.weights);
  d.ptr(p.envelopes + 4, single);
  p.pobj = d.alloc(0x18);
  d.ptr(p.pobj + 8, p.descs);
  d.half(p.pobj + 0x0C, 0xA001); d.half(p.pobj + 0x0E, 1);
  d.ptr(p.pobj + 0x10, p.list);
  d.ptr(p.pobj + 0x14, p.envelopes);
  // The rigid mesh: position (8-bit index), a direct RGBA8 color, coordinate (8-bit index).
  p.descs2 = d.alloc(0x18 * 4);
  descriptor(p.descs2, 9, 2, 1, 4, 12, p.positions);
  descriptor(p.descs2 + 0x18, 11, 1, 1, 5, 0, 0xFFFFFFFFu);
  descriptor(p.descs2 + 0x30, 13, 2, 1, 4, 8, coords);
  d.word(p.descs2 + 0x48, 0xFF);
  p.list2 = d.alloc(32, 32);
  {
    uint8_t* l = &d.data[p.list2];
    l[0] = 0x90; l[1] = 0; l[2] = 3;   // one triangle
    for (uint32_t v = 0; v < 3; ++v) {
      uint8_t* q = l + 3 + v * 6;
      q[0] = (uint8_t)v; q[1] = 0xFF; q[2] = 0x80; q[3] = 0x40; q[4] = 0xFF; q[5] = (uint8_t)v;
    }
  }
  p.pobj2 = d.alloc(0x18);
  d.ptr(p.pobj2 + 8, p.descs2);
  d.half(p.pobj2 + 0x0C, 0x8000); d.half(p.pobj2 + 0x0E, 1);
  d.ptr(p.pobj2 + 0x10, p.list2);
  d.ptr(p.pobj + 4, p.pobj2);

  p.dobj = d.alloc(0x10);
  d.ptr(p.dobj + 8, p.mobj);
  d.ptr(p.dobj + 0x0C, p.pobj);
  d.ptr(p.joint1 + 0x10, p.dobj);
  return p.joint0;
}

// A material animation tree over the model: joint 1's display object gets a material animation with
// a color track and a texture animation (an image track over a table of two images, a palette table).
uint32_t make_matanim(Dat& d, Parts& p) {
  p.matanim_root = d.alloc(0x0C);
  p.matanim_joint = d.alloc(0x0C);
  d.ptr(p.matanim_root, p.matanim_joint);
  p.images = d.alloc(8);
  d.ptr(p.images, p.image); d.ptr(p.images + 4, p.image);
  const uint32_t palettes = d.alloc(4);
  d.ptr(palettes, p.palette);
  p.texanim = d.alloc(0x18);
  d.ptr(p.texanim + 8, make_animation(d, 1, &p));
  d.ptr(p.texanim + 0x0C, p.images);
  d.ptr(p.texanim + 0x10, palettes);
  d.half(p.texanim + 0x14, 2); d.half(p.texanim + 0x16, 1);
  p.matanim = d.alloc(0x10);
  d.ptr(p.matanim + 4, make_animation(d, 10));
  d.ptr(p.matanim + 8, p.texanim);
  d.ptr(p.matanim_joint + 8, p.matanim);
  return p.matanim_root;
}

Bytes make_costume(Parts* parts = nullptr) {
  Dat d;
  Parts p;
  d.alloc(0x20);   // so that no part sits at data offset 0
  const uint32_t root = make_model(d, p);
  const uint32_t matanim = make_matanim(d, p);
  d.root(root, "PlyMario5K_Share_joint");
  d.root(matanim, "PlyMario5K_Share_matanim_joint");
  if (parts) *parts = p;
  return d.build();
}

Bytes make_stage(Parts* parts = nullptr) {
  Dat d;
  Parts p;
  d.alloc(0x20);
  const uint32_t root = make_model(d, p);
  const uint32_t matanim = make_matanim(d, p);
  // A second model with a shape mesh: two key shapes of three vertices.
  const uint32_t shape_joint = make_joint(d, 0, false);
  {
    const uint32_t positions = d.alloc(72, 32);
    for (uint32_t i = 0; i < 18; ++i) d.real(positions + i * 4, (float)i);
    const uint32_t desc = d.alloc(0x18);
    d.word(desc, 9); d.word(desc + 4, 2); d.word(desc + 8, 1); d.word(desc + 0x0C, 4); d.half(desc + 0x12, 12);
    d.ptr(desc + 0x14, positions);
    const uint32_t first = d.alloc(4), second = d.alloc(4);
    d.data[first] = 0; d.data[first + 1] = 1; d.data[first + 2] = 2;
    d.data[second] = 3; d.data[second + 1] = 4; d.data[second + 2] = 5;
    const uint32_t lists = d.alloc(8);
    d.ptr(lists, first); d.ptr(lists + 4, second);
    p.shape_set = d.alloc(0x1C);
    d.half(p.shape_set, 1); d.half(p.shape_set + 2, 2);
    d.word(p.shape_set + 4, 3);
    d.ptr(p.shape_set + 8, desc);
    d.ptr(p.shape_set + 0x0C, lists);
    const uint32_t descs = d.alloc(0x30);
    d.word(descs, 9); d.word(descs + 4, 2); d.word(descs + 8, 1); d.word(descs + 0x0C, 4); d.half(descs + 0x12, 12);
    d.ptr(descs + 0x14, positions);
    d.word(descs + 0x18, 0xFF);
    p.shape_list = d.alloc(32, 32);
    uint8_t* l = &d.data[p.shape_list];
    l[0] = 0x90; l[1] = 0; l[2] = 3; l[3] = 0; l[4] = 1; l[5] = 2;
    p.shape_pobj = d.alloc(0x18);
    d.ptr(p.shape_pobj + 8, descs);
    d.half(p.shape_pobj + 0x0C, 0x9000); d.half(p.shape_pobj + 0x0E, 1);
    d.ptr(p.shape_pobj + 0x10, p.shape_list);
    d.ptr(p.shape_pobj + 0x14, p.shape_set);
    const uint32_t colors = d.alloc(0x14), mobj = d.alloc(0x18), dobj = d.alloc(0x10);
    d.ptr(mobj + 0x0C, colors);
    d.ptr(dobj + 8, mobj);
    d.ptr(dobj + 0x0C, p.shape_pobj);
    d.ptr(shape_joint + 0x10, dobj);
  }
  // The shape animation over it: joint -> list per display object -> list per mesh -> animation.
  const uint32_t shape_anim = d.alloc(8), shape_dobj = d.alloc(8), shape_root = d.alloc(0x0C);
  d.ptr(shape_anim + 4, make_animation(d, 1));
  d.ptr(shape_dobj + 4, shape_anim);
  d.ptr(shape_root + 8, shape_dobj);

  // A joint animation tree over the first model, and the lists of the model records.
  p.animjoint = d.alloc(0x14);
  const uint32_t animchild = d.alloc(0x14);
  d.ptr(p.animjoint, animchild);
  d.ptr(animchild + 8, make_animation(d, 5));
  auto list_of = [&](uint32_t tree, uint32_t entries = 1) {
    const uint32_t list = d.alloc(4 * (entries + 1));
    for (uint32_t i = 0; i < entries; ++i) d.ptr(list + i * 4, tree);
    return list;
  };
  // A camera, a light list with one infinite light, fog.
  auto position = [&] { const uint32_t w = d.alloc(0x14); d.real(w + 4, 1); return w; };
  p.camera = d.alloc(0x38);
  d.half(p.camera + 6, 1);
  d.ptr(p.camera + 0x18, position());
  d.ptr(p.camera + 0x1C, position());
  d.real(p.camera + 0x28, 1); d.real(p.camera + 0x2C, 1000); d.real(p.camera + 0x30, 30); d.real(p.camera + 0x34, 1.2f);
  p.light_desc = d.alloc(0x1C);
  d.half(p.light_desc + 8, 1);
  d.ptr(p.light_desc + 0x10, position());
  p.light = d.alloc(8);
  d.ptr(p.light, p.light_desc);
  const uint32_t lights = d.alloc(8);
  d.ptr(lights, p.light);
  const uint32_t fog = d.alloc(0x14);
  d.word(fog, 2); d.real(fog + 8, 10); d.real(fog + 0x0C, 500);
  // Collision: four vertices, two lines, one joint.
  p.collision = d.alloc(0x30);
  {
    const uint32_t vertices = d.alloc(32), lines = d.alloc(32), joints = d.alloc(0x28);
    for (uint32_t l = 0; l < 2; ++l) {
      d.half(lines + l * 16, l * 2); d.half(lines + l * 16 + 2, l * 2 + 1);
      for (uint32_t k = 0; k < 4; ++k) d.half(lines + l * 16 + 4 + k * 2, 0xFFFF);
    }
    d.half(joints + 2, 2);   // the top lines: both
    d.half(joints + 0x26, 4);
    d.ptr(p.collision, vertices); d.word(p.collision + 4, 4);
    d.ptr(p.collision + 8, lines); d.word(p.collision + 12, 2);
    d.half(p.collision + 0x12, 2);
    d.ptr(p.collision + 0x24, joints); d.word(p.collision + 0x28, 1);
  }
  p.links = d.alloc(8);
  d.half(p.links, 0);
  p.spline = d.alloc(0x18);
  {
    const uint32_t points = d.alloc(36);
    d.half(p.spline + 2, 3);
    d.ptr(p.spline + 8, points);
  }
  const uint32_t splines = d.alloc(4);
  d.ptr(splines, p.spline);
  p.pairs = d.alloc(8);
  d.half(p.pairs, 1); d.half(p.pairs + 2, 4);
  d.half(p.pairs + 4, 2); d.half(p.pairs + 6, 150);
  p.points = d.alloc(0x0C);
  d.ptr(p.points, root);
  d.ptr(p.points + 4, p.pairs);
  d.word(p.points + 8, 2);
  const uint32_t materials = d.alloc(4);
  d.ptr(materials, p.mobj);

  p.models = d.alloc(0x34 * 2);
  d.ptr(p.models, root);
  d.ptr(p.models + 4, list_of(p.animjoint));
  d.ptr(p.models + 8, list_of(matanim));
  d.ptr(p.models + 0x10, p.camera);
  d.ptr(p.models + 0x18, lights);
  d.ptr(p.models + 0x1C, fog);
  d.ptr(p.models + 0x20, p.links); d.word(p.models + 0x24, 1);
  d.ptr(p.models + 0x34, shape_joint);
  d.ptr(p.models + 0x34 + 0x0C, list_of(shape_root));

  p.head = d.alloc(0x30);
  d.ptr(p.head, p.points); d.word(p.head + 4, 1);
  d.ptr(p.head + 8, p.models); d.word(p.head + 0x0C, 2);
  d.ptr(p.head + 0x10, splines); d.word(p.head + 0x14, 1);
  d.ptr(p.head + 0x28, materials); d.word(p.head + 0x2C, 1);

  // The quake model: the first model's tree again would be loaded twice, so a joint of its own.
  const uint32_t quake_joint = make_joint(d, 0, false), quake_anim = d.alloc(0x14), quake = d.alloc(0x10);
  d.ptr(quake, quake_joint);
  d.ptr(quake + 4, list_of(quake_anim, 4));
  const uint32_t plit = d.alloc(8);
  d.ptr(plit, p.light);
  const uint32_t param = d.alloc(0x100);

  d.root(p.head, "map_head");
  d.root(p.collision, "coll_data");
  d.root(param, "grGroundParam");
  d.root(plit, "map_plit");
  d.root(quake, "quake_model_set");
  if (parts) *parts = p;
  return d.build();
}

// ---------------------------------------------------------------------------------------------
// The second reading: the file gone through the way the game's loaders and the renderer go through
// it, with every read watched. Written from the game's code, not from the check: jobj.c JObjLoad
// and HSD_JObjAddAnimAll, dobj.c, mobj.c, tobj.c, pobj.c, aobj.c, fobj.c, gr/ground.c, and the
// renderer's display-list and texture reads (gx_core.cpp).
// ---------------------------------------------------------------------------------------------
struct Violation { std::string what; };

class Shadow {
 public:
  Shadow(const Bytes& file, bool stage) : file_(file), stage_(stage) {}

  // Empty, or the first thing that goes wrong.
  std::string run() {
    try {
      open();
      if (stage_) stage(); else costume();
    } catch (const Violation& v) {
      return v.what;
    }
    return {};
  }

 private:
  const Bytes& file_;
  const bool stage_;
  const uint8_t* d_ = nullptr;
  uint64_t block_ = 0, end_ = 0;   // the data block's length; bytes from its start to the file's end
  std::set<uint32_t> listed_, cleared_;
  std::map<std::string, uint32_t> roots_;
  std::set<uint32_t> loaded_;      // joints the game has made objects for (its id table)
  std::vector<uint32_t> order_;    // the joints of the tree being loaded
  uint64_t steps_ = 0;

  [[noreturn]] void bad(const std::string& what) { throw Violation{what}; }
  void step(uint64_t count = 1) {
    steps_ += count;
    if (steps_ > 60000000ull) bad("the game would not finish with this file (work without end)");
  }
  void range(uint64_t at, uint64_t count, const char* what) {
    if (at > end_ || count > end_ - at) bad(std::string("a read outside the file: ") + what);
  }
  uint32_t r8(uint64_t at, const char* what) { range(at, 1, what); return d_[at]; }
  uint32_t r16(uint64_t at, const char* what) { range(at, 2, what); return (uint32_t)(d_[at] << 8 | d_[at + 1]); }
  uint32_t r32(uint64_t at, const char* what) {
    range(at, 4, what);
    return (uint32_t)d_[at] << 24 | (uint32_t)d_[at + 1] << 16 | (uint32_t)d_[at + 2] << 8 | d_[at + 3];
  }
  float rf(uint64_t at, const char* what) { const uint32_t u = r32(at, what); float f; std::memcpy(&f, &u, 4); return f; }
  // A pointer as the game has it after loading the file: a listed word is an address in the block
  // (even when it holds 0), a slot the game cleared is NULL, any other word that is not 0 is an
  // address nobody checked.
  bool ptr(uint64_t field, uint32_t* target, const char* what) {
    const uint32_t value = r32(field, what);
    if (!(field & 3) && listed_.count((uint32_t)field)) { *target = value; return true; }
    if (!(field & 3) && cleared_.count((uint32_t)field)) return false;
    if (value) bad(std::string("the game follows a value that is no address in the file: ") + what);
    return false;
  }

  void open() {
    if (file_.size() < 0x20) bad("no header");
    const uint64_t data = get32(file_, 4), relocations = get32(file_, 8), publics = get32(file_, 12), externs = get32(file_, 16);
    const uint64_t table = 0x20 + data + relocations * 4, strings = table + (publics + externs) * 8;
    if (get32(file_, 0) != file_.size() || strings > file_.size()) bad("the container does not hold together");
    d_ = file_.data() + 0x20;
    block_ = data;
    end_ = file_.size() - 0x20;
    for (uint64_t i = 0; i < relocations; ++i) {
      const uint32_t field = get32(file_, 0x20 + data + i * 4);
      if (uint64_t(field) + 4 > data) bad("a relocation outside the data block");
      if (get32(file_, 0x20 + field) > data) bad("a relocated word outside the data block");
      listed_.insert(field);
    }
    for (uint64_t i = 0; i < publics + externs; ++i) {
      const uint32_t at = get32(file_, table + i * 8);
      const uint64_t name = strings + get32(file_, table + i * 8 + 4);
      if (name >= file_.size()) bad("a symbol outside the file");
      const char* text = (const char*)file_.data() + name;
      const size_t length = strnlen(text, file_.size() - name);
      if (i < publics) { roots_.emplace(std::string(text, length), at); continue; }
      // lbArchive_InitializeDAT: every slot of the chain becomes NULL.
      uint32_t slot = at;
      for (uint64_t n = 0; slot != 0xFFFFFFFFu && uint64_t(slot) + 4 <= data && n <= data / 4; ++n) {
        cleared_.insert(slot);
        slot = get32(file_, 0x20 + slot);
      }
    }
  }

  // ---- loading (JObjLoad and what it calls) ----
  void load_tree(uint32_t root) {
    order_.clear();
    struct Item { uint32_t at, depth; };
    std::vector<Item> stack{{root, 0}};
    while (!stack.empty()) {
      const Item item = stack.back();
      stack.pop_back();
      step();
      if (item.depth > 4000) bad("the joint loader calls itself more than 4000 deep");
      const uint32_t j = item.at;
      range(j, 0x40, "a joint");
      const uint32_t flags = r32(j + 4, "a joint");
      uint32_t target;
      if (ptr(j + 0x0C, &target, "a joint's next")) stack.push_back({target, item.depth + 1});
      if (!(flags & 0x1000) && ptr(j + 0x08, &target, "a joint's child")) stack.push_back({target, item.depth + 1});
      if (flags & 0x1000) bad("an instance joint (its child must already be loaded: the game stops otherwise)");
      if (ptr(j + 0x3C, &target, "a joint's constraint")) bad("a constraint (its expressions are not read here)");
      if (ptr(j + 0x38, &target, "a joint's bind matrix")) range(target, 48, "a bind matrix");
      loaded_.insert(j);
      order_.push_back(j);
    }
    const std::vector<uint32_t> joints = order_;
    for (const uint32_t j : joints) {
      const uint32_t flags = r32(j + 4, "a joint");
      uint32_t target;
      if (flags & 0x4000) { ptr(j + 0x10, &target, "a joint's spline"); continue; }
      if (flags & 0x20) {
        // The particle list's links are followed unrelocated; the game cuts a list that leaves the block.
        if (r32(j + 0x10, "a particle joint") != 0) bad("a particle joint's list (links that are no addresses)");
        continue;
      }
      if (ptr(j + 0x10, &target, "a joint's display object")) display_objects(target);
    }
  }

  void display_objects(uint32_t first) {
    uint32_t count = 0;
    for (uint32_t d = first;;) {
      step();
      if (++count > 4000) bad("the display object loader calls itself more than 4000 deep");
      range(d, 0x10, "a display object");
      uint32_t target;
      if (!ptr(d + 8, &target, "a display object's material")) bad("a display object without a material is set up and drawn (a null read)");
      material(target);
      if (ptr(d + 0x0C, &target, "a display object's mesh")) meshes(target);
      if (!ptr(d + 4, &target, "a display object's next")) break;
      d = target;
    }
  }

  void material(uint32_t m) {
    range(m, 0x18, "a material");
    if ((r32(m + 4, "a material") & 0x60000000u) == 0x20000000u) bad("the game stops: a material's blending flags");
    uint32_t target;
    const bool textured = ptr(m + 8, &target, "a material's texture");
    const uint32_t first = target;
    if (!ptr(m + 0x0C, &target, "a material's colors")) bad("a material's colors are copied from a null address");
    range(target, 0x14, "a material's colors");
    if (ptr(m + 0x14, &target, "a material's pixel settings")) range(target, 12, "a material's pixel settings");
    if (!textured) return;
    uint32_t count = 0;
    for (uint32_t t = first;;) {
      step();
      if (++count > 4000) bad("the texture loader calls itself more than 4000 deep");
      texture(t);
      if (!ptr(t + 4, &target, "a texture's next")) break;
      t = target;
    }
  }

  static uint64_t level_bytes(uint32_t format, uint32_t w, uint32_t h) {
    uint32_t bits, tw, th;
    switch (format) {
      case 0: case 8: case 14: bits = 4; tw = 8; th = 8; break;
      case 1: case 2: case 9: bits = 8; tw = 8; th = 4; break;
      case 3: case 4: case 5: case 10: bits = 16; tw = 4; th = 4; break;
      case 6: bits = 32; tw = 4; th = 4; break;
      default: return 0;
    }
    return (uint64_t)((w + tw - 1) / tw * tw) * ((h + th - 1) / th * th) * bits / 8;
  }

  // What the renderer reads for an image: GX keeps a size as 10 bits of (size - 1).
  uint32_t image(uint32_t i) {
    range(i, 0x18, "an image descriptor");
    // The game does not load an image with a side of 0 (tobj.c HSD_TObjSetup): nothing of it is read.
    if (!r16(i + 4, "an image") || !r16(i + 6, "an image")) return r32(i + 8, "an image");
    const uint32_t width = ((r16(i + 4, "an image") - 1) & 0x3FF) + 1, height = ((r16(i + 6, "an image") - 1) & 0x3FF) + 1;
    const uint32_t format = r32(i + 8, "an image");
    float high = rf(i + 0x14, "an image");
    if (!(high > 0)) high = 0;
    if (high > 10) high = 10;
    uint32_t levels = r32(i + 0x0C, "an image") ? (uint32_t)std::ceil(high) + 1 : 1;
    uint32_t target;
    if (!ptr(i, &target, "an image's data")) bad("the game stops: an image without data");
    if (!level_bytes(format, 8, 8)) bad("the renderer stops: a texture format it does not know");
    uint64_t bytes = 0;
    for (uint32_t level = 0, w = width, h = height; level < levels; ++level) {
      bytes += level_bytes(format, w, h);
      if (w == 1 && h == 1) break;
      w = std::max(1u, w / 2); h = std::max(1u, h / 2);
    }
    range(target, bytes, "an image's pixels");
    return format;
  }
  void palette(uint32_t l) {
    range(l, 0x10, "a palette descriptor");
    uint32_t target;
    if (!ptr(l, &target, "a palette's data")) bad("a palette is loaded from a null address");
    range(target, (uint64_t)((r16(l + 0x0C, "a palette") + 15) / 16) * 32, "a palette's colors");
  }

  void texture(uint32_t t) {
    range(t, 0x5C, "a texture");
    const uint32_t id = r32(t + 8, "a texture");
    if (id > 7) bad("a texture map number past GX's eight indexes the game's own tables");
    if (!r8(t + 0x3C, "a texture") || !r8(t + 0x3D, "a texture")) bad("the game stops: a texture repeated zero times");
    uint32_t target;
    if (!ptr(t + 0x4C, &target, "a texture's image")) bad("the game stops: a texture without an image");
    const uint32_t format = image(target);
    // An image with a side of 0: the game leaves the texture before it loads the image or a palette.
    if (!r16(target + 4, "an image") || !r16(target + 6, "an image")) return;
    const bool has_palette = ptr(t + 0x50, &target, "a texture's palette");
    if (has_palette) palette(target);
    else if (format == 8 || format == 9 || format == 10) bad("the game stops: a color-index image without a palette");
    if (ptr(t + 0x54, &target, "a texture's level-of-detail settings")) range(target, 0x10, "level-of-detail settings");
    if (ptr(t + 0x58, &target, "a texture's color settings")) range(target, 0x20, "color settings");
  }

  struct Attr { uint32_t type = 0, count = 0, format = 0, stride = 0, array = 0; bool has_array = false; };
  struct Format {
    bool posmtx = false, texmtx[8] = {};
    Attr pos, nrm, col[2], tex[8];
    bool nrm_three = false;
    std::vector<std::pair<uint32_t, Attr>> order;   // (attribute number, descriptor) as listed
  };
  static uint32_t comp(uint32_t format) { static const uint32_t b[] = {1, 1, 2, 2, 4, 4, 4, 4}; return b[format & 7]; }

  Format descriptors(uint32_t v) {
    Format f;
    for (uint32_t k = 0;; ++k) {
      step();
      if (k > 4000) bad("a vertex descriptor list without an end");
      const uint32_t e = v + k * 0x18;
      const uint32_t attribute = r32(e, "a vertex descriptor list");
      if (attribute == 0xFF) break;
      Attr a;
      a.type = r32(e + 4, "a vertex descriptor"); a.count = r32(e + 8, "a vertex descriptor");
      a.format = r32(e + 0x0C, "a vertex descriptor"); a.stride = r16(e + 0x12, "a vertex descriptor");
      if (a.type > 3) bad("a vertex attribute type GX does not have");
      if (a.type >= 2) a.has_array = ptr(e + 0x14, &a.array, "a vertex array");
      f.order.emplace_back(attribute, a);
      if (attribute == 0) f.posmtx = a.type & 1;
      else if (attribute <= 8) f.texmtx[attribute - 1] = a.type & 1;
      else if (attribute == 9) f.pos = a;
      else if (attribute == 10 || attribute == 25) { f.nrm = a; f.nrm_three = a.count == 2; if (a.count == 2 || attribute == 25) f.nrm.count = 1; }
      else if (attribute == 11 || attribute == 12) f.col[attribute - 11] = a;
      else if (attribute >= 13 && attribute <= 20) f.tex[attribute - 13] = a;
      else bad("a vertex attribute the game's GX calls do not know");
      if (attribute >= 9 && a.format > 5) bad("a component format GX does not have");
    }
    return f;
  }

  void indexed(const Attr& a, uint32_t index, uint32_t bytes, const char* what) {
    if (!a.has_array) bad(std::string("an indexed attribute without an array: ") + what);
    range((uint64_t)a.array + (uint64_t)a.stride * index, bytes, what);
  }

  // The renderer's reading of a display list (gx_core.cpp run_display_list, build_desc, decode_run).
  void display_list(const Format& f, uint32_t list, uint32_t size) {
    static const uint32_t csize[] = {2, 3, 4, 2, 3, 4, 4, 4};
    uint32_t vertex = (f.posmtx ? 1 : 0);
    for (bool m : f.texmtx) vertex += m ? 1 : 0;
    auto width = [](const Attr& a, uint32_t direct) { return a.type == 1 ? direct : a.type == 2 ? 1u : a.type == 3 ? 2u : 0u; };
    const uint32_t pos_bytes = comp(f.pos.format) * (f.pos.count ? 3 : 2);
    vertex += width(f.pos, pos_bytes);
    if (f.nrm.type == 1) vertex += comp(f.nrm.format) * (f.nrm.count ? 9 : 3);
    else if (f.nrm.type == 2) vertex += (f.nrm.count && f.nrm_three) ? 3 : 1;
    else if (f.nrm.type == 3) vertex += (f.nrm.count && f.nrm_three) ? 6 : 2;
    for (const Attr& c : f.col) vertex += width(c, csize[c.format & 7]);
    for (const Attr& t : f.tex) vertex += width(t, comp(t.format) * (t.count ? 2 : 1));
    range(list, size, "a display list");
    uint32_t used = 0;
    while (used < size) {
      const uint32_t op = d_[list + used];
      if (op == 0) { ++used; continue; }
      if (op == 0x08 || op == 0x10 || (op >= 0x20 && op <= 0x38) || op == 0x40 || op == 0x61)
        bad("a display list holds a command that changes the renderer's state or calls another list");
      if (op < 0x80 || op >= 0xC0) break;   // the renderer stops reading the list here
      if (op & 7) bad("a display list draws in a vertex format the game never set");
      if (used + 3 > size) break;
      const uint32_t count = (uint32_t)(d_[list + used + 1] << 8 | d_[list + used + 2]);
      if ((uint64_t)used + 3 + (uint64_t)count * vertex > size) break;   // an incomplete command: not run
      step(count);
      for (uint32_t v = 0; v < count; ++v) {
        const uint8_t* q = d_ + list + used + 3 + (size_t)v * vertex;
        if (f.posmtx) ++q;
        for (bool m : f.texmtx) if (m) ++q;
        auto fetch = [&](const Attr& a, uint32_t direct, uint32_t read, const char* what) {
          if (a.type == 1) q += direct;
          else if (a.type == 2) { indexed(a, *q, read, what); q += 1; }
          else if (a.type == 3) { indexed(a, (uint32_t)(q[0] << 8 | q[1]), read, what); q += 2; }
        };
        fetch(f.pos, pos_bytes, pos_bytes, "a position by index");
        if (f.nrm.type == 1) q += comp(f.nrm.format) * (f.nrm.count ? 9 : 3);
        else if (f.nrm.type == 2) { indexed(f.nrm, *q, comp(f.nrm.format) * 3, "a normal by index"); q += (f.nrm.count && f.nrm_three) ? 3 : 1; }
        else if (f.nrm.type == 3) { indexed(f.nrm, (uint32_t)(q[0] << 8 | q[1]), comp(f.nrm.format) * 3, "a normal by index"); q += (f.nrm.count && f.nrm_three) ? 6 : 2; }
        for (const Attr& c : f.col) fetch(c, csize[c.format & 7], csize[c.format & 7], "a color by index");
        for (const Attr& t : f.tex) {
          const uint32_t bytes = comp(t.format) * (t.count ? 2 : 1);
          fetch(t, bytes, bytes, "a texture coordinate by index");
        }
      }
      used += 3 + count * vertex;
    }
  }

  // A shape mesh: the blend (pobj.c drawShapeAnim, the averaged kind) and the game's own reading of
  // the display list (interpretShapeAnimDisplayList) into buffers of 2000 vertices and normals.
  void shape_mesh(uint32_t po, const Format& f, uint32_t list, bool has_list, uint32_t size) {
    uint32_t s;
    if (!ptr(po + 0x14, &s, "a mesh's shape set")) bad("the game stops: a shape mesh without a shape set");
    range(s, 0x1C, "a shape set");
    const uint32_t flags = r16(s, "a shape set"), shapes = r16(s + 2, "a shape set");
    const int32_t vertices = (int32_t)r32(s + 4, "a shape set"), normals = (int32_t)r32(s + 0x10, "a shape set");
    if (flags & 2) bad("an additive shape set (blend weights are written by animation track number)");
    if (!(flags & 1)) bad("a shape set that is not averaged reads a blend table it never made");
    if (!shapes) bad("a shape set without a shape (shape number -1 is read)");
    if (vertices < 0 || vertices > 2000) bad("the game stops: more shape vertices than its buffer");
    auto blend = [&](uint32_t desc_field, uint32_t list_field, int32_t count, bool normal, bool* triple) {
      uint32_t desc, lists;
      if (!ptr(s + desc_field, &desc, "a shape set's descriptor")) bad("a shape set's descriptor is read from a null address");
      range(desc, 0x18, "a shape set's descriptor");
      const uint32_t attribute = r32(desc, "a shape descriptor"), type = r32(desc + 4, "a shape descriptor");
      const uint32_t components = r32(desc + 8, "a shape descriptor"), format = r32(desc + 0x0C, "a shape descriptor");
      const uint32_t stride = r16(desc + 0x12, "a shape descriptor");
      if (normal) *triple = attribute != 10;
      if (components != (normal ? 0u : 1u)) bad("the game stops: a shape array's component count");
      if (format > 4) bad("the game stops: a shape array's component type");
      uint32_t array;
      if (!ptr(desc + 0x14, &array, "a shape set's array")) bad("a shape array is read from a null address");
      if (!ptr(s + list_field, &lists, "a shape set's index lists")) bad("a shape set's index lists are read from a null address");
      const uint32_t bytes = comp(format) * (normal && *triple ? 9 : 3);
      for (uint32_t shape = 0; shape < shapes; ++shape) {
        uint32_t indices;
        if (!ptr(lists + shape * 4, &indices, "a shape's index list")) bad("a shape's index list is read from a null address");
        step((uint64_t)count);
        for (int32_t i = 0; i < count; ++i) {
          const uint32_t index = type == 3 ? r16((uint64_t)indices + (uint64_t)i * 2, "a shape's index list") : r8((uint64_t)indices + i, "a shape's index list");
          range((uint64_t)array + (uint64_t)index * stride, bytes, "a shape vertex by index");
        }
      }
    };
    bool triple = false;
    blend(8, 0x0C, vertices, false, &triple);
    uint32_t normal_desc;
    const bool has_normals = ptr(s + 0x14, &normal_desc, "a shape set's normal descriptor");
    if (has_normals) {
      if (normals < 0) bad("the game stops: a negative normal count");
      bool three = r32(normal_desc, "a shape descriptor") != 10;
      if ((uint64_t)normals * (three ? 3 : 1) > 2000) bad("the game stops: more shape normals than its buffer");
      if (normals) blend(0x14, 0x18, normals, true, &triple);
    } else if (normals) {
      bad("a shape set counts normals and has no normal array (a null read)");
    }
    if (!has_list || !size) return;
    range(list, size, "a display list");
    uint32_t l = 0;
    while (l + 3 < size) {
      const uint32_t op = r8((uint64_t)list + l, "a display list");
      if ((op & 0xF8) == 0) break;
      const uint32_t count = r16((uint64_t)list + l + 1, "a display list");
      uint32_t m = 3;
      step(count);
      for (uint32_t i = 0; i < count; ++i) {
        for (const auto& entry : f.order) {
          const uint32_t attribute = entry.first;
          const Attr& a = entry.second;
          uint32_t index = r8((uint64_t)list + l + m++, "a shape mesh's display list");
          auto wide = [&] { index = index << 8 | r8((uint64_t)list + l + m++, "a shape mesh's display list"); };
          if (attribute <= 8) continue;
          if (attribute == 9 || attribute == 10 || attribute == 25) {
            if (a.type == 3) wide();
            if (attribute == 25) index = index * 3 + 2;
            if (index >= 2000) bad("a shape mesh's display list reads past the game's buffer of 2000");
          } else if (attribute >= 13 && attribute <= 20) {
            if (a.type == 3) wide();
            indexed(a, index, comp(a.format) * (a.count ? 2 : 1), "a texture coordinate by index");
          } else if (attribute == 11 || attribute == 12) {
            static const uint32_t csize[] = {2, 3, 4, 2, 3, 4, 4, 4};
            if (a.type == 3) { wide(); indexed(a, index, csize[a.format & 7], "a color by index"); }
            else if (a.type == 2) indexed(a, index, csize[a.format & 7], "a color by index");
            else m += csize[a.format & 7] - 1;
          } else if (a.type == 3) {
            wide();
          }
        }
      }
      // GXBegin with a format other than 0 would read a format the game never set.
      if (op < 0x80 || op >= 0xC0 || (op & 7)) bad("a shape mesh's display list begins a primitive GX does not have");
      l += m;
    }
  }

  void meshes(uint32_t first) {
    uint32_t count = 0;
    for (uint32_t po = first;;) {
      step();
      if (++count > 4000) bad("the mesh loader calls itself more than 4000 deep");
      range(po, 0x18, "a mesh");
      uint32_t target, descs;
      if (!ptr(po + 8, &descs, "a mesh's vertex descriptors")) bad("a mesh's vertex descriptors are read from a null address");
      const Format f = descriptors(descs);
      const uint32_t type = r16(po + 0x0C, "a mesh") & 0x3000, size = r16(po + 0x0E, "a mesh") * 32;
      uint32_t list = 0;
      const bool has_list = ptr(po + 0x10, &list, "a mesh's display list");
      if (type == 0x3000) bad("the game stops: a mesh of an unknown type");
      if (type == 0x1000) {
        shape_mesh(po, f, list, has_list, size);
      } else {
        if (type == 0x2000) {
          if (ptr(po + 0x14, &target, "a mesh's envelope list")) {
            for (uint32_t slot = 0;; ++slot) {
              step();
              if (slot > 100000) bad("an envelope list without an end");
              uint32_t weights;
              if (!ptr(target + slot * 4, &weights, "an envelope list")) break;
              uint32_t entries = 0;
              bool blended = false;
              for (;; ++entries) {
                step();
                if (entries > 100000) bad("an envelope without an end");
                uint32_t joint;
                if (!ptr(weights + entries * 8, &joint, "an envelope's joint")) break;
                if (!loaded_.count(joint)) bad("the game stops: an envelope names a joint that was not loaded");
                const float weight = rf(weights + entries * 8 + 4, "an envelope's weight");
                if (entries == 0) blended = !(weight >= 1.0f - 1.1920929e-7f);
                uint32_t bind;
                if (slot < 10 && blended && !ptr(joint + 0x38, &bind, "a joint's bind matrix"))
                  bad("the game stops: a blended joint without a bind matrix");
              }
              if (slot < 10 && !entries) bad("the game stops: an envelope without a joint");
            }
          }
        } else if (ptr(po + 0x14, &target, "a mesh's joint")) {
          if (!loaded_.count(target)) bad("the game stops: a mesh bound to a joint that was not loaded");
        }
        if (has_list && size) display_list(f, list, size);
      }
      if (!ptr(po + 4, &target, "a mesh's next")) break;
      po = target;
    }
  }

  // ---- animations ----
  // One track, played to its end (fobj.c FObjLoadData, FObjLoadWait).
  void track(uint32_t t) {
    range(t, 0x14, "an animation track");
    const uint32_t length = r32(t + 4, "an animation track");
    const uint32_t value_frac = r8(t + 0x0D, "an animation track"), slope_frac = r8(t + 0x0E, "an animation track");
    uint32_t data;
    if (!ptr(t + 0x10, &data, "an animation track's keys")) {
      if (length) bad("an animation track's keys are read from a null address");
      return;
    }
    auto width = [](uint32_t frac) -> uint32_t {
      if (frac == 0) return 4;
      switch (frac & 0xE0) { case 0x20: case 0x40: return 2; case 0x60: case 0x80: return 1; default: return 0; }
    };
    uint64_t pos = 0;
    uint32_t pack = 0, op = 0;
    auto byte = [&] { return r8((uint64_t)data + pos++, "an animation track's keys"); };
    for (uint64_t turns = 0;; ++turns) {
      if (turns > 4000000) bad("an animation track that holds the game in one frame");
      if (pos >= length) return;
      if (pack == 0) {
        const uint32_t head = byte();
        op = head & 0xF;
        pack = ((head >> 4) & 7) + 1;
        if (head & 0x80) {
          uint32_t shift = 3, more;
          do { more = byte(); pack += (more & 0x7F) << (shift & 31); shift += 7; } while (more & 0x80);
        }
      }
      --pack;
      if (op < 1 || op > 6) { pack = 0; continue; }   // the interpreter stops; the run passes a frame at a time
      if (op == 5) { for (uint32_t i = 0; i < width(slope_frac); ++i) byte(); continue; }
      for (uint32_t i = 0; i < width(value_frac); ++i) byte();
      if (op == 4) for (uint32_t i = 0; i < width(slope_frac); ++i) byte();
      if (pos >= length) return;
      uint32_t more;
      do { more = byte(); } while (more & 0x80);
    }
  }

  void animation(uint32_t a) {
    range(a, 0x10, "an animation");
    uint32_t target;
    if (ptr(a + 8, &target, "an animation's tracks")) {
      uint32_t count = 0;
      for (uint32_t t = target;;) {
        step();
        if (++count > 4000) bad("the track loader calls itself more than 4000 deep");
        track(t);
        uint32_t next;
        if (!ptr(t, &next, "a track's next")) break;
        t = next;
      }
    }
    // A joint the animation names is loaded as a joint tree unless it already is one.
    if (ptr(a + 0x0C, &target, "an animation's joint") && !loaded_.count(target)) {
      const std::vector<uint32_t> keep = order_;
      load_tree(target);
      order_ = keep;
    }
  }

  // HSD_TObjAddAnimAll for one texture chain.
  void texture_animations(uint32_t textures, uint32_t texanims) {
    uint32_t count = 0;
    for (uint32_t t = textures;;) {
      if (++count > 4000) bad("a texture list without an end");
      const uint32_t id = r32(t + 8, "a texture");
      uint32_t turns = 0;
      for (uint32_t ta = texanims;;) {
        step();
        if (++turns > 1000000) bad("the game loops for ever looking for a texture's animation");
        range(ta, 0x18, "a texture animation");
        uint32_t target;
        if (r32(ta + 4, "a texture animation") == id) {
          if (ptr(ta + 8, &target, "a texture animation's animation")) animation(target);
          const uint32_t images = r16(ta + 0x14, "a texture animation"), palettes = r16(ta + 0x16, "a texture animation");
          // Any image of the table can become the texture's (a key picks one by number).
          if (ptr(ta + 0x0C, &target, "a texture animation's image table")) {
            for (uint32_t i = 0; i < images; ++i) {
              uint32_t one;
              if (ptr((uint64_t)target + i * 4, &one, "a texture animation's image")) image(one);
            }
          }
          if (palettes) {
            if (!ptr(ta + 0x10, &target, "a texture animation's palette table")) bad("a palette table is read from a null address");
            for (uint32_t i = 0; i < palettes; ++i) {
              uint32_t one;
              if (ptr((uint64_t)target + i * 4, &one, "a texture animation's palette")) palette(one);
            }
          }
          break;
        }
        if (!ptr(ta, &target, "a texture animation's next")) break;
        ta = target;
      }
      uint32_t next;
      if (!ptr(t + 4, &next, "a texture's next")) break;
      t = next;
    }
  }

  // HSD_JObjAddAnimAll: the three animation trees laid over the joint tree, joint by joint.
  struct Trio { uint32_t joint; bool has_a, has_m, has_s; uint32_t a, m, s; };
  void add_animations(uint32_t joint, bool has_a, uint32_t a, bool has_m, uint32_t m, bool has_s, uint32_t s) {
    std::vector<Trio> stack{{joint, has_a, has_m, has_s, a, m, s}};
    while (!stack.empty()) {
      const Trio t = stack.back();
      stack.pop_back();
      step();
      const uint32_t flags = r32(t.joint + 4, "a joint");
      uint32_t target;
      if (t.has_a) {
        range(t.a, 0x14, "an animation joint");
        if (ptr(t.a + 8, &target, "an animation joint's animation")) animation(target);
        r32(t.a + 0x0C, "an animation joint");   // a constraint animation: applied to constraints, and there are none
      }
      uint32_t dobj;
      if (!(flags & (0x4000 | 0x20)) && ptr(t.joint + 0x10, &dobj, "a joint's display object")) {
        uint32_t ma = 0, sd = 0;
        bool has_ma = t.has_m && ptr(t.m + 8, &ma, "a material animation joint's animation");
        bool has_sd = t.has_s && ptr(t.s + 8, &sd, "a shape animation joint's list");
        for (uint32_t d = dobj;;) {
          step();
          // The meshes first (HSD_PObjAddAnimAll), then the material.
          uint32_t shape;
          if (has_sd && ptr(sd + 4, &shape, "a shape animation list")) {
            uint32_t po;
            bool more = ptr(d + 0x0C, &po, "a display object's mesh"), has_shape = true;
            while (more) {
              if ((r16(po + 0x0C, "a mesh") & 0x3000) != 0x1000) bad("the game stops: a shape animation on a mesh that is not a shape mesh");
              if (has_shape) {
                if (ptr(shape + 4, &target, "a shape animation's animation")) animation(target);
                has_shape = ptr(shape, &shape, "a shape animation's next");
              }
              more = ptr(po + 4, &po, "a mesh's next");
            }
          }
          uint32_t mobj;
          if (has_ma && ptr(d + 8, &mobj, "a display object's material")) {
            range(ma, 0x10, "a material animation");
            if (ptr(ma + 4, &target, "a material animation's animation")) animation(target);
            uint32_t textures, texanims;
            if (ptr(mobj + 8, &textures, "a material's texture") && ptr(ma + 8, &texanims, "a material animation's texture animation"))
              texture_animations(textures, texanims);
          }
          if (!ptr(d + 4, &d, "a display object's next")) break;
          if (has_ma) has_ma = ptr(ma, &ma, "a material animation's next");
          if (has_sd) has_sd = ptr(sd, &sd, "a shape animation list's next");
        }
      }
      if (flags & 0x1000) continue;
      uint32_t child, ca = 0, cm = 0, cs = 0;
      bool has_ca = t.has_a && ptr(t.a, &ca, "an animation joint's child");
      bool has_cm = t.has_m && ptr(t.m, &cm, "a material animation joint's child");
      bool has_cs = t.has_s && ptr(t.s, &cs, "a shape animation joint's child");
      for (bool more = ptr(t.joint + 8, &child, "a joint's child"); more; more = ptr(child + 0x0C, &child, "a joint's next")) {
        stack.push_back({child, has_ca, has_cm, has_cs, ca, cm, cs});
        if (has_ca) has_ca = ptr(ca + 4, &ca, "an animation joint's next");
        if (has_cm) has_cm = ptr(cm + 4, &cm, "a material animation joint's next");
        if (has_cs) has_cs = ptr(cs + 4, &cs, "a shape animation joint's next");
      }
    }
  }

  // ---- a costume: the fighter's tree and its material animation, the hats ----
  void costume() {
    if (get32(file_, 16)) bad("slots named for another file are never cleared in a costume handed to one port");
    for (const auto& r : roots_) {
      static const std::string tail = "_joint";
      if (r.first.size() < tail.size() || r.first.compare(r.first.size() - tail.size(), tail.size(), tail) != 0) continue;
      if (r.first.find("matanim") != std::string::npos || r.first.find("animjoint") != std::string::npos) continue;
      load_tree(r.second);
      const std::string matanim = r.first.substr(0, r.first.size() - tail.size()) + "_matanim_joint";
      const auto m = roots_.find(matanim);
      if (m != roots_.end()) add_animations(r.second, false, 0, true, m->second, false, 0);
    }
  }

  // ---- a stage: the map and what hangs on it ----
  void world_object(uint32_t w) {
    range(w, 0x14, "a position descriptor");
    uint32_t target;
    if (ptr(w + 0x10, &target, "a position descriptor's constraint")) bad("a constraint (its expressions are not read here)");
  }
  void lights(uint32_t list) {
    for (uint32_t i = 0;; ++i) {
      step();
      if (i > 100000) bad("a light list without an end");
      uint32_t slot, desc, target;
      if (!ptr((uint64_t)list + i * 4, &slot, "a light list")) break;
      if (!ptr(slot, &desc, "a light's descriptor")) bad("the game stops: a light without a descriptor");
      uint32_t count = 0;
      for (uint32_t l = desc;;) {
        step();
        if (++count > 100000) bad("a light descriptor list without an end");
        range(l, 0x1C, "a light descriptor");
        const uint32_t type = r16(l + 8, "a light descriptor") & 3, attenuation = r16(l + 0x0A, "a light descriptor");
        if (type >= 1 && ptr(l + 0x10, &target, "a light's position")) world_object(target);
        if (type == 3 && ptr(l + 0x14, &target, "a light's interest")) world_object(target);
        if (type >= 2) {
          if (!ptr(l + 0x18, &target, "a light's attenuation")) bad("a light's attenuation is read from a null address");
          range(target, attenuation ? 0x18 : type == 2 ? 0x0C : 0x14, "a light's attenuation");
        }
        if (!ptr(l + 4, &l, "a light descriptor's next")) break;
      }
      uint32_t animations, first;
      if (ptr(slot + 4, &animations, "a light's animation list") && ptr(animations, &first, "a light's animation list")) {
        uint32_t turns = 0;
        for (uint32_t a = first;;) {
          if (++turns > 100000) bad("a light animation list without an end");
          range(a, 0x10, "a light animation");
          if (ptr(a + 4, &target, "a light animation's animation")) animation(target);
          for (uint32_t k = 8; k < 0x10; k += 4) {
            uint32_t part, inner;
            if (ptr(a + k, &part, "a light's position animation") && ptr(part, &inner, "a light's position animation")) animation(inner);
          }
          if (!ptr(a, &a, "a light animation's next")) break;
        }
      }
    }
  }
  void anim_lists(uint32_t record, bool has_joint, uint32_t joint, uint32_t fixed = 0) {
    // Each list is taken by number; here every number up to the first empty slot of any list.
    uint32_t lists[3] = {};
    bool has[3];
    for (uint32_t k = 0; k < 3; ++k) has[k] = ptr(record + 4 + k * 4, &lists[k], "a model's animation list");
    for (uint32_t i = 0;; ++i) {
      if (i > 100000) bad("an animation list without an end");
      uint32_t tree[3] = {};
      bool any = false, present[3];
      for (uint32_t k = 0; k < 3; ++k) {
        present[k] = has[k] && ptr((uint64_t)lists[k] + i * 4, &tree[k], "a model's animation list");
        if (!present[k]) has[k] = has[k] && i < fixed;
        any = any || present[k];
      }
      if (!any && i >= fixed) break;
      if (has_joint && any) add_animations(joint, present[0], tree[0], present[1], tree[1], present[2], tree[2]);
    }
  }
  void stage() {
    const auto head_root = roots_.find("map_head");
    if (head_root == roots_.end()) bad("no stage map");
    const uint32_t head = head_root->second;
    range(head, 0x30, "the stage map");
    uint32_t target;
    int32_t collision_joints = 0;
    const auto coll = roots_.find("coll_data");
    if (coll != roots_.end()) collision_joints = (int32_t)r32((uint64_t)coll->second + 0x28, "the collision header");
    // The point tables: every pair is read; a joint is stored under each id in a table of 261.
    int32_t count = (int32_t)r32(head + 4, "the stage map");
    if (count > 0) {
      if (!ptr(head, &target, "the stage map's point tables")) bad("the point tables are read from a null address");
      for (int32_t i = 0; i < count; ++i) {
        step();
        const uint64_t entry = (uint64_t)target + (uint64_t)i * 0x0C;
        const int32_t pairs = (int32_t)r32(entry + 8, "a point table");
        uint32_t list;
        if (pairs <= 0) continue;
        if (!ptr(entry + 4, &list, "a point table's pairs")) bad("a point table's pairs are read from a null address");
        step((uint64_t)pairs);
        for (int32_t k = 0; k < pairs; ++k) {
          const int id = (int16_t)r16((uint64_t)list + (uint64_t)k * 4 + 2, "a point table's pairs");
          if (id < 0 || id >= 261) bad("a write outside the game's table of 261 stage points");
        }
      }
    }
    count = (int32_t)r32(head + 0x0C, "the stage map");
    uint32_t models = 0;
    if (count > 0 && !ptr(head + 8, &models, "the stage map's model list")) bad("the model list is read from a null address");
    for (int32_t m = 0; m < count; ++m) {
      step();
      const uint64_t record64 = (uint64_t)models + (uint64_t)m * 0x34;
      range(record64, 0x34, "a model record");
      const uint32_t record = (uint32_t)record64;
      uint32_t joint = 0;
      const bool has_joint = ptr(record, &joint, "a model's joint tree");
      if (has_joint && !loaded_.count(joint)) load_tree(joint);
      anim_lists(record, has_joint, joint);
      if (ptr(record + 0x10, &target, "a model's camera")) {
        range(target, 0x30, "a camera descriptor");
        const uint32_t projection = r16(target + 6, "a camera descriptor");
        if (projection < 1 || projection > 3) bad("the game stops: a camera of an unknown projection");
        range(target, projection == 1 ? 0x38 : 0x40, "a camera descriptor");
        uint32_t part;
        if (ptr(target + 0x18, &part, "a camera's position")) world_object(part);
        if (ptr(target + 0x1C, &part, "a camera's interest")) world_object(part);
        if (ptr(target + 0x24, &part, "a camera's up vector")) range(part, 12, "a camera's up vector");
      }
      if (ptr(record + 0x18, &target, "a model's light list")) lights(target);
      if (ptr(record + 0x1C, &target, "a model's fog")) {
        range(target, 0x14, "a fog descriptor");
        uint32_t adjust;
        if (ptr(target + 4, &adjust, "a fog descriptor's adjustment")) range(adjust, 0x44, "a fog adjustment");
      }
      const int32_t links = (int32_t)r32(record + 0x24, "a model record");
      if (links > 0) {
        if (!ptr(record + 0x20, &target, "a model's collision links")) bad("a model's collision links are read from a null address");
        for (int32_t i = 0; i < links; ++i) {
          const int joint_number = (int16_t)r16((uint64_t)target + (uint64_t)i * 6, "a model's collision links");
          if (joint_number < 0 || joint_number >= collision_joints) bad("a model moves a collision joint the stage does not have");
        }
      }
      const int32_t numbers = (int32_t)r32(record + 0x30, "a model record");
      if (numbers != 0) {
        if (!ptr(record + 0x2C, &target, "a model's joint numbers")) bad("a model's joint numbers are read from a null address");
        if (numbers < 0) bad("a joint number count below zero is counted down for ever");
        range(target, (uint64_t)numbers * 2, "a model's joint numbers");
      }
    }
    count = (int32_t)r32(head + 0x14, "the stage map");
    if (count > 0 && ptr(head + 0x10, &target, "the stage map's splines")) range(target, (uint64_t)count * 4, "the stage map's splines");
    count = (int32_t)r32(head + 0x1C, "the stage map");
    if (count > 0) {
      if (!ptr(head + 0x18, &target, "the stage map's light settings")) bad("the light settings are read from a null address");
      range(target, (uint64_t)count * 8, "the stage map's light settings");
    }
    count = (int32_t)r32(head + 0x24, "the stage map");
    if (count > 0) {
      if (!ptr(head + 0x20, &target, "the stage map's shadow lights")) bad("the shadow lights are read from a null address");
      range(target, (uint64_t)count * 8, "the stage map's shadow lights");
    }
    count = (int32_t)r32(head + 0x2C, "the stage map");
    if (count > 0 && ptr(head + 0x28, &target, "the stage map's material list")) {
      for (int32_t i = 0; i < count; ++i) {
        uint32_t one;
        if (ptr((uint64_t)target + (uint64_t)i * 4, &one, "a listed material")) range(one, 8, "a listed material (the game writes a flag into it)");
      }
    }
    const auto plit = roots_.find("map_plit");
    if (plit != roots_.end()) lights(plit->second);
    const auto quake = roots_.find("quake_model_set");
    if (quake != roots_.end()) {
      uint32_t joint, list;
      range(quake->second, 0x10, "the quake model");
      const bool has_joint = ptr(quake->second, &joint, "the quake model's joint tree");
      if (has_joint && !loaded_.count(joint)) load_tree(joint);
      if (!ptr(quake->second + 4, &list, "the quake model's animations")) bad("the quake model's animations are read from a null address");
      for (uint32_t i = 0; i < 4; ++i) {
        uint32_t tree;
        if (ptr((uint64_t)list + i * 4, &tree, "the quake model's animations") && has_joint) add_animations(joint, true, tree, false, 0, false, 0);
      }
    }
  }
};

// ---------------------------------------------------------------------------------------------
// Changes
// ---------------------------------------------------------------------------------------------
struct Layout {
  bool ok = false;
  uint32_t data = 0, relocations = 0, publics = 0, externs = 0;
  size_t table = 0, strings = 0;
  std::vector<uint32_t> fields;   // the relocation table's entries that lie in the data block
};
Layout layout_of(const Bytes& f) {
  Layout l;
  if (f.size() < 0x20) return l;
  l.data = get32(f, 4); l.relocations = get32(f, 8); l.publics = get32(f, 12); l.externs = get32(f, 16);
  const uint64_t table = 0x20ull + l.data + (uint64_t)l.relocations * 4, strings = table + ((uint64_t)l.publics + l.externs) * 8;
  if (strings > f.size()) return l;
  l.table = (size_t)table; l.strings = (size_t)strings;
  for (uint32_t i = 0; i < l.relocations; ++i) {
    const uint32_t field = get32(f, 0x20 + l.data + (size_t)i * 4);
    if ((uint64_t)field + 4 <= l.data) l.fields.push_back(field);
  }
  l.ok = true;
  return l;
}

// A file with `field` taken out of the relocation table (the word keeps its value).
Bytes unlisted(const Bytes& f, uint32_t field) {
  const Layout l = layout_of(f);
  Bytes out = f;
  for (uint32_t i = 0; i < l.relocations; ++i) {
    const size_t at = 0x20 + l.data + (size_t)i * 4;
    if (get32(f, at) != field) continue;
    out.erase(out.begin() + at, out.begin() + at + 4);
    put32(out, 8, l.relocations - 1);
    put32(out, 0, (uint32_t)out.size());
    return out;
  }
  return out;
}
// A file with the word at `field` listed as an address.
Bytes listed(const Bytes& f, uint32_t field) {
  const Layout l = layout_of(f);
  Bytes out = f;
  const size_t at = 0x20 + l.data + (size_t)l.relocations * 4;
  out.insert(out.begin() + at, 4, 0);
  put32(out, at, field);
  put32(out, 8, l.relocations + 1);
  put32(out, 0, (uint32_t)out.size());
  return out;
}

uint32_t interesting(Rng& rng, const Layout& l, uint32_t old) {
  switch (rng.below(16)) {
    case 0: return 0;
    case 1: return 1;
    case 2: return 0xFFFFFFFFu;
    case 3: return 0x80000000u;
    case 4: return 0x7FFFFFFFu;
    case 5: return l.data;
    case 6: return l.data - 1;
    case 7: return l.data - 4 - rng.below(64);
    case 8: return rng.below(l.data ? l.data : 1);
    case 9: return rng.below(l.data ? l.data : 1) & ~3u;
    case 10: return old + 1 + rng.below(8);
    case 11: return old - 1 - rng.below(8);
    case 12: return old * 2;
    case 13: return old ^ (1u << rng.below(32));
    case 14: return 0xFFFFu >> rng.below(16);
    default: return (uint32_t)rng.next();
  }
}

// One to three changes. `what` says which, for a report.
Bytes changed(const Bytes& base, const Layout& l, Rng& rng, const std::vector<const Bytes*>& others, std::string* what) {
  Bytes f = base;
  what->clear();
  if (!l.ok || !l.data) { if (!f.empty()) f[rng.below((uint32_t)f.size())] ^= 0xFF; *what = "byte"; return f; }
  // A place worth changing: a field of a structure some listed word leads to, or near a listed word.
  auto place = [&](uint32_t span) -> uint32_t {
    if (l.fields.empty() || rng.chance(12)) return rng.below(l.data);
    const uint32_t field = l.fields[rng.below((uint32_t)l.fields.size())];
    const uint32_t from = rng.chance(3) ? field : get32(base, 0x20 + field);
    const uint32_t at = from + rng.below(span);
    return at < l.data ? at : rng.below(l.data);
  };
  const uint32_t rounds = 1 + rng.below(3);
  for (uint32_t r = 0; r < rounds; ++r) {
    const Layout now = layout_of(f);
    if (!now.ok || now.data != l.data) break;
    char note[96] = "";
    switch (rng.below(20)) {
      case 0: case 1: case 2: case 3: {   // a word of a structure
        const uint32_t at = place(0x60) & ~3u;
        if ((uint64_t)at + 4 > l.data) break;
        const uint32_t old = get32(f, 0x20 + at), value = interesting(rng, l, old);
        put32(f, 0x20 + at, value);
        std::snprintf(note, sizeof note, "word %X: %X -> %X", at, old, value);
      } break;
      case 4: case 5: {   // a 16-bit count
        const uint32_t at = place(0x60) & ~1u;
        if ((uint64_t)at + 2 > l.data) break;
        static const uint32_t values[] = {0, 1, 2, 0xFF, 0x100, 0x3FF, 0x400, 0x7FFF, 0x8000, 0xFFFF};
        const uint32_t value = rng.chance(3) ? (uint32_t)rng.next() & 0xFFFF : values[rng.below(10)];
        put16(f, 0x20 + at, value);
        std::snprintf(note, sizeof note, "half %X -> %X", at, value);
      } break;
      case 6: case 7: {   // a byte
        const uint32_t at = place(0x60);
        f[0x20 + at] = rng.chance(2) ? (uint8_t)rng.next() : (uint8_t)(f[0x20 + at] ^ (1u << rng.below(8)));
        std::snprintf(note, sizeof note, "byte %X", at);
      } break;
      case 8: case 9: case 10: {   // a listed word: another listed word's value, or a value near it
        if (now.fields.empty()) break;
        const uint32_t field = now.fields[rng.below((uint32_t)now.fields.size())];
        const uint32_t old = get32(f, 0x20 + field);
        uint32_t value;
        switch (rng.below(5)) {
          case 0: value = get32(f, 0x20 + now.fields[rng.below((uint32_t)now.fields.size())]); break;
          case 1: value = now.fields[rng.below((uint32_t)now.fields.size())]; break;
          case 2: value = old + 4 * (1 + rng.below(16)); break;
          case 3: value = old - 4 * (1 + rng.below(16)); break;
          default: value = interesting(rng, l, old); break;
        }
        put32(f, 0x20 + field, value);
        std::snprintf(note, sizeof note, "address at %X: %X -> %X", field, old, value);
      } break;
      case 11: {   // a word listed as an address
        const uint32_t at = place(0x60) & ~3u;
        if ((uint64_t)at + 4 > l.data) break;
        f = listed(f, at);
        std::snprintf(note, sizeof note, "list %X", at);
      } break;
      case 12: {   // an address taken out of the table
        if (now.fields.empty()) break;
        const uint32_t field = now.fields[rng.below((uint32_t)now.fields.size())];
        f = unlisted(f, field);
        std::snprintf(note, sizeof note, "unlist %X", field);
      } break;
      case 13: {   // a relocation entry itself
        if (!now.relocations) break;
        const size_t at = 0x20 + now.data + (size_t)rng.below(now.relocations) * 4;
        put32(f, at, interesting(rng, l, get32(f, at)));
        std::snprintf(note, sizeof note, "relocation entry");
      } break;
      case 14: {   // bytes moved inside the data block
        const uint32_t length = 4 << rng.below(6), from = place(0x60) & ~3u, to = place(0x60) & ~3u;
        if ((uint64_t)from + length > l.data || (uint64_t)to + length > l.data) break;
        std::memmove(&f[0x20 + to], &f[0x20 + from], length);
        std::snprintf(note, sizeof note, "move %X bytes %X -> %X", length, from, to);
      } break;
      case 15: {   // bytes of another file at the same place
        if (others.empty()) break;
        const Bytes& other = *others[rng.below((uint32_t)others.size())];
        const uint32_t length = 4 << rng.below(7), at = place(0x60) & ~3u;
        if ((uint64_t)at + length > l.data || (uint64_t)0x20 + at + length > other.size()) break;
        std::memcpy(&f[0x20 + at], &other[0x20 + at], length);
        std::snprintf(note, sizeof note, "splice %X bytes at %X", length, at);
      } break;
      case 16: {   // a run of one value
        const uint32_t length = 1 + rng.below(64), at = place(0x60);
        if ((uint64_t)at + length > l.data) break;
        std::memset(&f[0x20 + at], rng.chance(2) ? 0 : 0xFF, length);
        std::snprintf(note, sizeof note, "fill %X at %X", length, at);
      } break;
      case 17: {   // the header
        const uint32_t at = rng.below(5) * 4;
        put32(f, at, rng.chance(2) ? interesting(rng, l, get32(f, at)) : get32(f, at) + rng.below(9) - 4);
        std::snprintf(note, sizeof note, "header %X", at);
      } break;
      case 18: {   // cut short
        const size_t keep = rng.chance(2) ? (size_t)rng.below((uint32_t)f.size()) : f.size() - 1 - rng.below(64 < f.size() ? 64 : (uint32_t)f.size() - 1);
        f.resize(keep);
        if (rng.chance(2) && f.size() >= 4) put32(f, 0, (uint32_t)f.size());
        std::snprintf(note, sizeof note, "cut to %zX", keep);
      } break;
      default: {   // the root and string tables
        if (now.table >= f.size()) break;
        const size_t at = now.table + rng.below((uint32_t)(f.size() - now.table));
        f[at] = (uint8_t)rng.next();
        std::snprintf(note, sizeof note, "tables");
      } break;
    }
    if (note[0]) { if (!what->empty()) *what += "; "; *what += note; }
  }
  return f;
}

// ---------------------------------------------------------------------------------------------
// Running a step so that a fault is counted, not fatal
// ---------------------------------------------------------------------------------------------
#ifdef _WIN32
int run_guarded(void (*fn)(void*), void* context) {
  __try {
    fn(context);
    return 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return (int)GetExceptionCode();
  }
}
// A copy of `size` bytes that ends where a page no read may touch begins, and starts after one.
class GuardedCopy {
  uint8_t* base_ = nullptr;
  size_t room_ = 0, page_ = 4096;
 public:
  explicit GuardedCopy(size_t most) {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    page_ = info.dwPageSize;
    room_ = (most + page_ - 1) / page_ * page_;
    base_ = (uint8_t*)VirtualAlloc(nullptr, room_ + 2 * page_, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    DWORD old;
    if (base_) VirtualProtect(base_ + page_, room_, PAGE_READWRITE, &old);
  }
  ~GuardedCopy() { if (base_) VirtualFree(base_, 0, MEM_RELEASE); }
  const uint8_t* place(const Bytes& bytes) {
    if (!base_ || bytes.size() > room_) return nullptr;
    uint8_t* at = base_ + page_ + room_ - bytes.size();
    if (!bytes.empty()) std::memcpy(at, bytes.data(), bytes.size());
    return at;
  }
};
#else
int run_guarded(void (*fn)(void*), void* context) { fn(context); return 0; }
class GuardedCopy {
  Bytes copy_;
 public:
  explicit GuardedCopy(size_t) {}
  const uint8_t* place(const Bytes& bytes) { copy_ = bytes; return copy_.data(); }
};
#endif

struct Totals {
  uint64_t tried = 0, accepted = 0, refused = 0, unchanged = 0;
  uint64_t check_faults = 0, shadow_violations = 0, later_faults = 0, later_refused_form = 0, served = 0, served_refused_by_check = 0;
  uint64_t offline_served = 0, stage_forms = 0, kept = 0;
  std::map<std::string, uint64_t> reasons;
};

struct Source {
  std::string name;
  Kind kind = Kind::Costume;
  Bytes bytes;
  Layout layout;
  std::string slot;   // a costume's own slot ("PlMrNr.dat"), when its roots name one
};

std::string lower_name(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

struct Job {
  const Source* source;
  const Bytes* input;
  const uint8_t* guarded;
  host::model_check::Verdict verdict;
  std::string shadow, note;
  bool served_ok = false, served_checked = true, offline_ok = false;
  bool stage_form = false, stage_checked = true;
};
void job_check(void* p) {
  Job& j = *(Job*)p;
  j.verdict = host::model_check::check(j.source->kind, j.guarded, j.input->size());
}
void job_shadow(void* p) {
  Job& j = *(Job*)p;
  j.shadow = Shadow(*j.input, j.source->kind == Kind::Stage).run();
}
// The host's later stages on a file the check accepted.
void job_later(void* p) {
  Job& j = *(Job*)p;
  const Bytes& in = *j.input;
  std::string why;
  if (j.source->kind == Kind::Costume) {
    host::cosmetics::costume_draw_safe(in, &why);
    host::cosmetics::testing::costume_structure_safe(in, &j.source->bytes, &why);
    host::cosmetics::testing::inspect_dat(in);
    if (j.source->slot.empty()) return;
    const auto served = host::skins::costume_served_form(j.source->bytes, in, j.source->slot, host::skins::peer_skin_policy());
    j.served_ok = served.ok;
    if (served.ok) {
      const auto verdict = host::model_check::check(Kind::Costume, served.bytes);
      j.served_checked = verdict.ok;
      if (!verdict.ok) j.note = "the served form: " + verdict.reason;
      std::string same;
      if (!host::skins::skeleton_identical(j.source->bytes, served.bytes, &same)) j.note = "a served skeleton is not the reference's: " + same;
    }
    const auto offline = host::skins::costume_offline_form(j.source->bytes, in, j.source->slot);
    j.offline_ok = offline.ok;
    if (offline.ok && !host::model_check::check(Kind::Costume, offline.bytes).ok) j.served_checked = false;
    const auto wearer = host::skins::wearer_form(j.source->bytes, in, j.source->slot, true);
    if (wearer.ok != served.ok || wearer.bytes != served.bytes) j.note = "the wearer's online form is not the peer form";
  } else {
    host::cosmetics::stage_draw_safe(in, &why);
    host::cosmetics::testing::stage_structure_safe(in, &why);
    host::cosmetics::stage_gameplay_matches(j.source->bytes, in, &why);
    Bytes online;
    if (host::cosmetics::stage_online_form(j.source->bytes, in, &online, &why, lower_name(j.source->name))) {
      j.stage_form = true;
      if (!online.empty()) {
        const auto verdict = host::model_check::check(Kind::Stage, online);
        j.stage_checked = verdict.ok;
        if (!verdict.ok) j.note = "the stage's online form: " + verdict.reason + " (" + why + ")";
      }
    }
  }
}

// One input through the three steps. Returns false when something that must hold did not.
bool one(const Source& source, const Bytes& input, const std::string& what, GuardedCopy& guard, Totals& t, bool later,
         bool base = false, bool* served = nullptr) {
  Job job{&source, &input, guard.place(input), {}, {}, {}};
  bool ok = true;
  auto report = [&](const char* kind, const std::string& detail) {
    std::fprintf(stderr, "FINDING (%s) %s [%s]: %s\n", kind, source.name.c_str(), what.c_str(), detail.c_str());
    ok = false;
  };
  ++t.tried;
  if (!job.guarded) { report("test", "the input does not fit the guarded copy"); return false; }
  if (const int code = run_guarded(job_check, &job)) {
    ++t.check_faults;
    char text[64]; std::snprintf(text, sizeof text, "the check faulted (%08X)", (unsigned)code);
    report("check", text);
    return false;
  }
  if (!job.verdict.ok) {
    ++t.refused;
    // The reason's kind: its text without the numbers and the tree's name.
    std::string kind = job.verdict.reason;
    const size_t colon = kind.find(": ");
    if (colon != std::string::npos && colon < 48) kind = kind.substr(colon + 2);
    const size_t bracket = kind.find(" (");
    if (bracket != std::string::npos) kind.resize(bracket);
    ++t.reasons[kind];
    if (base) report("check", "a file that must pass is refused: " + job.verdict.reason);
    return ok;
  }
  ++t.accepted;
  if (const int code = run_guarded(job_shadow, &job)) {
    ++t.later_faults;
    char text[64]; std::snprintf(text, sizeof text, "the second reading faulted (%08X)", (unsigned)code);
    report("second reading", text);
  } else if (!job.shadow.empty()) {
    ++t.shadow_violations;
    report("accepted, but", job.shadow);
  }
  if (!later) return ok;
  if (const int code = run_guarded(job_later, &job)) {
    ++t.later_faults;
    char text[64]; std::snprintf(text, sizeof text, "a later stage faulted (%08X)", (unsigned)code);
    report("later stage", text);
    return false;
  }
  if (job.served_ok) ++t.served; else ++t.later_refused_form;
  if (served) *served = job.served_ok;
  if (job.offline_ok) ++t.offline_served;
  if (job.stage_form) ++t.stage_forms;
  if (!job.served_checked || !job.stage_checked) { ++t.served_refused_by_check; report("later stage", "the check refuses what a later stage serves"); }
  if (!job.note.empty()) report("later stage", job.note);
  if (base && source.kind == Kind::Costume && !source.slot.empty() && !job.served_ok) report("later stage", "a file that must pass is not served as itself");
  return ok;
}

// ---------------------------------------------------------------------------------------------
// The disc's files
// ---------------------------------------------------------------------------------------------
std::string lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}
bool holds(const Bytes& bytes, const char* text) {
  const size_t n = std::strlen(text);
  return std::search(bytes.begin(), bytes.end(), text, text + n) != bytes.end();
}
Bytes read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
void add_source(std::vector<Source>& sources, const std::string& name, Kind kind, Bytes bytes) {
  Source s;
  s.name = name; s.kind = kind; s.bytes = std::move(bytes);
  s.layout = layout_of(s.bytes);
  if (kind == Kind::Costume) {
    const auto identity = host::cosmetics::testing::inspect_dat(s.bytes);
    if (identity.ok) s.slot = identity.target_path;
  }
  sources.push_back(std::move(s));
}
// Every costume and stage file of a GameCube disc image (its file table: 12 bytes an entry).
bool add_disc(std::vector<Source>& sources, const std::string& iso) {
  std::ifstream in(fs::u8path(iso), std::ios::binary);
  if (!in) return false;
  uint8_t header[8];
  in.seekg(0x424);
  in.read((char*)header, 8);
  const uint32_t table = (uint32_t)header[0] << 24 | header[1] << 16 | header[2] << 8 | header[3];
  const uint32_t size = (uint32_t)header[4] << 24 | header[5] << 16 | header[6] << 8 | header[7];
  if (!in || !size || size > (8u << 20)) return false;
  Bytes fst(size);
  in.seekg(table);
  in.read((char*)fst.data(), size);
  if (!in || size < 12) return false;
  const uint32_t entries = get32(fst, 8);
  if ((uint64_t)entries * 12 > size) return false;
  const size_t names = (size_t)entries * 12;
  size_t added = 0;
  for (uint32_t i = 1; i < entries; ++i) {
    const uint32_t word = get32(fst, (size_t)i * 12);
    if (word >> 24) continue;
    const size_t at = names + (word & 0xFFFFFF);
    if (at >= fst.size()) continue;
    const std::string name((const char*)&fst[at], strnlen((const char*)&fst[at], fst.size() - at));
    const std::string low = lower(name);
    if (low.size() < 5 || (low.compare(low.size() - 4, 4, ".dat") != 0 && low.compare(low.size() - 4, 4, ".usd") != 0)) continue;
    const bool stage = low.compare(0, 2, "gr") == 0, fighter = low.compare(0, 2, "pl") == 0;
    if (!stage && !fighter) continue;
    const uint32_t offset = get32(fst, (size_t)i * 12 + 4), length = get32(fst, (size_t)i * 12 + 8);
    if (!length || length > (64u << 20)) continue;
    Bytes bytes(length);
    in.seekg(offset);
    in.read((char*)bytes.data(), length);
    if (!in) { in.clear(); continue; }
    if (fighter && !holds(bytes, "_Share_joint")) continue;
    add_source(sources, name, stage ? Kind::Stage : Kind::Costume, std::move(bytes));
    ++added;
  }
  return added > 0;
}
void add_folder(std::vector<Source>& sources, const std::string& folder, Kind kind) {
  std::error_code ec;
  std::vector<fs::path> paths;
  for (const auto& entry : fs::recursive_directory_iterator(fs::u8path(folder), ec)) {
    if (!entry.is_regular_file(ec)) continue;
    const std::string ext = lower(entry.path().extension().string());
    if (ext == ".dat" || ext == ".usd") paths.push_back(entry.path());
  }
  std::sort(paths.begin(), paths.end());
  for (const auto& path : paths) {
    Bytes bytes = read_file(path);
    if (kind == Kind::Costume && !holds(bytes, "_Share_joint")) continue;
    if (kind == Kind::Stage && !holds(bytes, "map_head")) continue;
    if (!host::model_check::check(kind, bytes).ok) continue;   // a folder's files are a corpus, not a claim
    add_source(sources, path.filename().string(), kind, std::move(bytes));
  }
}

// ---------------------------------------------------------------------------------------------
// The cases with one known change each: what the check must refuse, and why.
// ---------------------------------------------------------------------------------------------
void material_texture_limit() {
  // A valid layered material may have nine or more textures, up to the 32-texture safety limit.
  for (const unsigned count : {8u, 9u, 32u, 33u}) {
    Dat dat;
    Parts parts;
    dat.alloc(0x20);
    const uint32_t root = make_model(dat, parts);
    dat.root(root, "PlyMario5K_Share_joint");
    uint32_t previous = parts.tobj2;
    for (unsigned i = 2; i < count; ++i) {
      const uint32_t next = dat.alloc(0x5C);
      std::copy_n(dat.data.begin() + parts.tobj, 0x5C, dat.data.begin() + next);
      dat.word(next + 4, 0);
      dat.word(next + 0x54, 0);
      dat.word(next + 0x58, 0);
      dat.ptr(next + 0x4C, parts.image);
      dat.ptr(previous + 4, next);
      previous = next;
    }
    const auto verdict = host::model_check::check(Kind::Costume, dat.build());
    if (count <= 32)
      expect(verdict.ok, "material with " + std::to_string(count) + " textures: " + verdict.reason);
    else
      expect(!verdict.ok && verdict.reason.find("more than 32 textures") != std::string::npos,
             "material with 33 textures must report the texture limit: " + verdict.reason);
  }
}

void known_cases() {
  Parts c, s;
  const Bytes costume = make_costume(&c), stage = make_stage(&s);
  {
    const auto verdict = host::model_check::check(Kind::Costume, costume);
    expect(verdict.ok, "the made costume passes (" + verdict.reason + ")");
    expect(verdict.facts.joints == 4 && verdict.facts.meshes == 2 && verdict.facts.images == 2 && verdict.facts.palettes == 1 &&
               verdict.facts.envelopes == 2 && verdict.facts.vertices == 7 && verdict.facts.tracks == 2,
           "the made costume: every part is read");
    expect(Shadow(costume, false).run().empty(), "the made costume: the second reading agrees (" + Shadow(costume, false).run() + ")");
    const auto stage_verdict = host::model_check::check(Kind::Stage, stage);
    expect(stage_verdict.ok, "the made stage passes (" + stage_verdict.reason + ")");
    expect(stage_verdict.facts.shape_sets == 1 && stage_verdict.facts.joints == 6, "the made stage: every part is read");
    expect(Shadow(stage, true).run().empty(), "the made stage: the second reading agrees (" + Shadow(stage, true).run() + ")");
    expect(!host::model_check::check(Kind::Stage, costume).ok, "a costume is no stage");
    expect(!host::model_check::check(Kind::Costume, nullptr, 0).ok && !host::model_check::check(Kind::Costume, costume.data(), 0x1F).ok,
           "no file and a cut header are refused");
  }
  struct Case { const char* name; Kind kind; std::function<Bytes()> make; const char* reason; };
  auto with = [](Bytes f, const std::function<void(Bytes&)>& change) { change(f); return f; };
  auto word = [&](const Bytes& base, uint32_t at, uint32_t value) { return with(base, [&](Bytes& f) { put32(f, 0x20 + at, value); }); };
  auto half = [&](const Bytes& base, uint32_t at, uint32_t value) { return with(base, [&](Bytes& f) { put16(f, 0x20 + at, value); }); };
  auto byte = [&](const Bytes& base, uint32_t at, uint32_t value) { return with(base, [&](Bytes& f) { f[0x20 + at] = (uint8_t)value; }); };
  const uint32_t costume_data = get32(costume, 4), stage_data = get32(stage, 4);
  const std::vector<Case> cases = {
      // The container.
      {"header size", Kind::Costume, [&] { return with(costume, [](Bytes& f) { put32(f, 0, (uint32_t)f.size() + 4); }); }, "header size"},
      {"cut short", Kind::Costume, [&] { Bytes f = costume; f.resize(f.size() - 9); put32(f, 0, (uint32_t)f.size()); return f; }, ""},
      {"relocation past the block", Kind::Costume, [&] { return with(costume, [&](Bytes& f) { put32(f, 0x20 + costume_data, costume_data); }); }, "relocation entry"},
      {"relocated twice", Kind::Costume, [&] { return listed(costume, c.joint0 + 8); }, "relocated twice"},
      {"a symbol of another file", Kind::Costume, [&] { return with(costume, [](Bytes& f) { put32(f, 16, 1); }); }, ""},
      // Joints.
      {"child past the file", Kind::Costume, [&] { return word(costume, c.joint0 + 8, costume_data - 8); }, "runs past the file"},
      {"child not listed", Kind::Costume, [&] { return unlisted(costume, c.joint0 + 8); }, "does not list as an address"},
      {"a joint tree that loops", Kind::Costume, [&] { return listed(word(costume, c.joint3 + 0x0C, c.joint1), c.joint3 + 0x0C); }, "reached twice"},
      {"an instance joint", Kind::Costume, [&] { return word(costume, c.joint2 + 4, 0x1001); }, "instance joint"},
      {"an unknown joint flag", Kind::Costume, [&] { return word(costume, c.joint2 + 4, 0x80000000u); }, "flag the game does not have"},
      {"a constraint", Kind::Costume, [&] { return listed(word(costume, c.joint2 + 0x3C, c.colors), c.joint2 + 0x3C); }, "constraint"},
      {"a particle list", Kind::Costume, [&] { return listed(word(word(costume, c.joint3 + 4, 0x20), c.joint3 + 0x10, c.colors), c.joint3 + 0x10); }, "particle"},
      {"a spline joint", Kind::Costume, [&] { return word(costume, c.joint3 + 4, 0x4000); }, "spline joint"},
      {"a bind matrix past the file", Kind::Costume, [&] { return word(costume, c.joint2 + 0x38, costume_data - 16); }, "bind matrix"},
      // Display objects and materials.
      {"no material", Kind::Costume, [&] { return unlisted(word(costume, c.dobj + 8, 0), c.dobj + 8); }, "no material"},
      {"a display object chain that loops", Kind::Costume, [&] { return listed(word(costume, c.dobj + 4, c.dobj), c.dobj + 4); }, "display objects"},
      {"no colors", Kind::Costume, [&] { return unlisted(word(costume, c.mobj + 0x0C, 0), c.mobj + 0x0C); }, "no colors"},
      {"blending flags", Kind::Costume, [&] { return word(costume, c.mobj + 4, 0x20000000); }, "blending flags"},
      {"pixel settings", Kind::Costume, [&] { return with(costume, [&](Bytes& f) { f[0x20 + get32(f, 0x20 + c.mobj + 0x14) + 5] = 9; }); }, "pixel settings"},
      // Textures, images, palettes.
      {"texture map 8", Kind::Costume, [&] { return word(costume, c.tobj + 8, 8); }, "texture map"},
      {"coordinate source", Kind::Costume, [&] { return word(costume, c.tobj + 0x0C, 21); }, "coordinate source"},
      {"wrap mode", Kind::Costume, [&] { return word(costume, c.tobj + 0x34, 3); }, "wrap mode"},
      {"repeat zero", Kind::Costume, [&] { return byte(costume, c.tobj + 0x3C, 0); }, "repeats zero"},
      {"no image", Kind::Costume, [&] { return unlisted(word(costume, c.tobj + 0x4C, 0), c.tobj + 0x4C); }, "no image"},
      {"a texture chain that loops", Kind::Costume, [&] { return listed(word(costume, c.tobj2 + 4, c.tobj), c.tobj2 + 4); }, "textures"},
      {"image size zero", Kind::Costume, [&] { return half(costume, c.image + 4, 0); }, "size is out of range"},
      {"image of no size on a mesh that is drawn", Kind::Costume, [&] { return half(half(costume, c.image + 4, 0), c.image + 6, 0); }, "has no size"},
      {"image wider than 1024", Kind::Costume, [&] { return half(costume, c.image + 4, 1025); }, "size is out of range"},
      {"image format", Kind::Costume, [&] { return word(costume, c.image + 8, 7); }, "format the game does not load"},
      {"image larger than its bytes", Kind::Costume, [&] { return half(half(costume, c.image + 4, 1024), c.image + 6, 1024); }, "image's data runs past"},
      {"mipmap levels past its bytes", Kind::Costume, [&] { return word(word(half(half(costume, c.image + 4, 512), c.image + 6, 512), c.image + 0x0C, 1), c.image + 0x14, bits(9.0f)); }, "image's data runs past"},
      {"a level range that is no number", Kind::Costume, [&] { return word(costume, c.image + 0x14, 0x7FC00000); }, "not a number"},
      {"a color-index image without a palette", Kind::Costume, [&] { return unlisted(word(costume, c.tobj2 + 0x50, 0), c.tobj2 + 0x50); }, "no palette"},
      {"palette entries past the file", Kind::Costume, [&] { return half(costume, c.palette + 0x0C, 16384); }, "palette's data"},
      {"palette entries zero", Kind::Costume, [&] { return half(costume, c.palette + 0x0C, 0); }, "entry count"},
      {"level-of-detail filter", Kind::Costume, [&] { return word(costume, c.lod, 6); }, "level-of-detail"},
      {"color operation", Kind::Costume, [&] { return byte(costume, c.tev, 16); }, "color settings"},
      // Meshes.
      {"no vertex descriptors", Kind::Costume, [&] { return unlisted(word(costume, c.pobj + 8, 0), c.pobj + 8); }, "no vertex descriptors"},
      {"a descriptor list without an end", Kind::Costume, [&] { return word(costume, c.descs + 0x60, 14); }, ""},
      {"an attribute GX does not have", Kind::Costume, [&] { return word(costume, c.descs + 0x30, 21); }, "does not draw"},
      {"an attribute twice", Kind::Costume, [&] { return word(costume, c.descs + 0x48, 9); }, "twice"},
      {"an indexed matrix index", Kind::Costume, [&] { return word(costume, c.descs + 4, 2); }, "matrix index attribute is not direct"},
      {"a component format", Kind::Costume, [&] { return word(costume, c.descs + 0x18 + 0x0C, 5); }, "position attribute"},
      {"no array for an indexed attribute", Kind::Costume, [&] { return unlisted(word(costume, c.descs + 0x18 + 0x14, 0), c.descs + 0x18 + 0x14); }, "no array"},
      {"an index past its array", Kind::Costume, [&] { return with(costume, [&](Bytes& f) { f[0x20 + c.list + 3 + 1] = 0xFF; f[0x20 + c.list + 3 + 2] = 0xFF; }); }, "largest index"},
      {"a stride that carries an index past the file", Kind::Costume, [&] { return half(costume, c.descs + 0x18 + 0x12, 0xFFFF); }, "largest index"},
      {"an 8-bit index past its array", Kind::Costume, [&] { return with(word(costume, c.descs2 + 0x14, costume_data - 32), [&](Bytes& f) { f[0x20 + c.list2 + 3] = 200; }); }, "largest index"},
      {"a display list past the file", Kind::Costume, [&] { return half(costume, c.pobj + 0x0E, 0xFFFF); }, "display list runs past"},
      {"a display list length and no list", Kind::Costume, [&] { return unlisted(word(costume, c.pobj + 0x10, 0), c.pobj + 0x10); }, "no display list"},
      {"a primitive past its list", Kind::Costume, [&] { return with(costume, [&](Bytes& f) { f[0x20 + c.list + 2] = 6; }); }, "runs past the list"},
      {"a register load in a display list", Kind::Costume, [&] { return byte(costume, c.list + 27, 0x08); }, "not a draw command"},
      {"a call in a display list", Kind::Costume, [&] { return byte(costume, c.list + 27, 0x40); }, "not a draw command"},
      {"another vertex format", Kind::Costume, [&] { return byte(costume, c.list, 0x99); }, "vertex format"},
      {"a matrix the mesh does not load", Kind::Costume, [&] { return byte(costume, c.list + 3, 6); }, "position matrix"},
      {"a matrix index GX does not have", Kind::Costume, [&] { return byte(costume, c.list + 3, 1); }, "position matrix"},
      {"a mesh chain that loops", Kind::Costume, [&] { return listed(word(costume, c.pobj2 + 4, c.pobj), c.pobj2 + 4); }, "meshes"},
      {"an unknown mesh type", Kind::Costume, [&] { return half(costume, c.pobj + 0x0C, 0x3000); }, "type the game stops on"},
      {"an unknown mesh flag", Kind::Costume, [&] { return half(costume, c.pobj2 + 0x0C, 0x8100); }, "flag the game does not have"},
      // Envelopes.
      {"an envelope joint outside its tree", Kind::Costume, [&] { return word(costume, c.weights, c.mobj); }, "not a joint of its tree"},
      {"an envelope without a joint", Kind::Costume, [&] { return unlisted(word(costume, c.weights, 0), c.weights); }, "names no joint"},
      {"an envelope joint not listed", Kind::Costume, [&] { return unlisted(costume, c.weights + 8); }, "does not list as an address"},
      {"a blended joint without a bind matrix", Kind::Costume, [&] { return unlisted(word(costume, c.joint3 + 0x38, 0), c.joint3 + 0x38); }, "no bind matrix"},
      {"a weight that is no number", Kind::Costume, [&] { return word(costume, c.weights + 4, 0x7FC00000); }, "not a number"},
      {"no envelope list", Kind::Costume, [&] { return unlisted(word(costume, c.pobj + 0x14, 0), c.pobj + 0x14); }, "no envelope list"},
      {"a rigid mesh bound to no joint", Kind::Costume, [&] { return listed(word(costume, c.pobj2 + 0x14, c.mobj), c.pobj2 + 0x14); }, "not a joint of its tree"},
      // Animations.
      {"a material animation tree that loops", Kind::Costume, [&] { return listed(word(costume, c.matanim_joint + 4, c.matanim_root), c.matanim_joint + 4); }, "reached twice"},
      {"a material animation list that loops", Kind::Costume, [&] { return listed(word(costume, c.matanim, c.matanim), c.matanim); }, "does not end"},
      {"a texture animation list that loops", Kind::Costume, [&] { return listed(word(costume, c.texanim, c.texanim), c.texanim); }, "does not end"},
      {"a texture animation's map", Kind::Costume, [&] { return word(costume, c.texanim + 4, 8); }, "texture map"},
      {"an image table past the file", Kind::Costume, [&] { return half(word(costume, c.texanim + 0x0C, costume_data - 8), c.texanim + 0x14, 200); }, ""},
      {"an image table too long", Kind::Costume, [&] { return half(costume, c.texanim + 0x14, 257); }, "table is too long"},
      {"an image count and no table", Kind::Costume, [&] { return unlisted(word(costume, c.texanim + 0x0C, 0), c.texanim + 0x0C); }, "no table"},
      {"an animation that names a joint", Kind::Costume, [&] { return listed(word(costume, c.animation + 0x0C, c.joint1), c.animation + 0x0C); }, "animation's joint"},
      {"an animation flag", Kind::Costume, [&] { return word(costume, c.animation, 1); }, "flag the game does not have"},
      {"a track kind", Kind::Costume, [&] { return byte(costume, c.track + 0x0C, 25); }, "unknown kind"},
      {"a track's keys past the file", Kind::Costume, [&] { return word(costume, c.track + 4, 0x000FFFFF); }, "runs past the file"},
      {"a track longer than the check reads", Kind::Costume, [&] { return word(costume, c.track + 4, 0x7FFFFFFF); }, "longer than the check reads"},
      {"a key past its track", Kind::Costume, [&] { return word(costume, c.track + 4, 2); }, "run past its length"},
      {"a key count that does not end", Kind::Costume, [&] { return with(costume, [&](Bytes& f) { std::memset(&f[0x20 + c.keys], 0xFF, 6); }); }, ""},
      {"a number format the game does not read", Kind::Costume, [&] { return byte(costume, c.track + 0x0D, 0xA0); }, "number format"},
      {"a track list that loops", Kind::Costume, [&] { return listed(word(costume, c.track, c.track), c.track); }, "tracks"},
      {"a length and no keys", Kind::Costume, [&] { return unlisted(word(costume, c.track + 0x10, 0), c.track + 0x10); }, "no keys"},
      // A stage.
      {"no stage map", Kind::Stage, [&] { return with(stage, [&](Bytes& f) { f[layout_of(f).strings] = 'x'; }); }, "no stage map"},
      {"a stage point past the game's table", Kind::Stage, [&] { return half(stage, s.pairs + 2, 261); }, "table of 261"},
      {"a stage point below zero", Kind::Stage, [&] { return half(stage, s.pairs + 6, 0xFFFF); }, "table of 261"},
      {"a point table past the file", Kind::Stage, [&] { return word(stage, s.points + 8, 4096); }, "runs past the file"},
      {"a point table count", Kind::Stage, [&] { return word(stage, s.points + 8, 0x80000000u); }, "count is out of range"},
      {"a model count past the file", Kind::Stage, [&] { return word(stage, s.head + 0x0C, 256); }, "runs past the file"},
      {"a model count past the check", Kind::Stage, [&] { return word(stage, s.head + 0x0C, 257); }, "more models"},
      {"a collision joint the stage does not have", Kind::Stage, [&] { return half(stage, s.links, 1); }, "collision joint"},
      {"collision links and none", Kind::Stage, [&] { return unlisted(word(stage, s.models + 0x20, 0), s.models + 0x20); }, "collision links"},
      {"a collision vertex count", Kind::Stage, [&] { return word(stage, s.collision + 4, 2049); }, "vertex count"},
      {"a collision line's vertex", Kind::Stage, [&] { return with(stage, [&](Bytes& f) { put16(f, 0x20 + get32(f, 0x20 + s.collision + 8), 4); }); }, "vertex out of range"},
      {"a camera's projection", Kind::Stage, [&] { return half(stage, s.camera + 6, 4); }, "projection"},
      {"a light without a descriptor", Kind::Stage, [&] { return unlisted(word(stage, s.light, 0), s.light); }, "no descriptor"},
      {"a point light without attenuation", Kind::Stage, [&] { return half(stage, s.light_desc + 8, 2); }, "attenuation"},
      {"a light list that does not end", Kind::Stage, [&] { return listed(word(stage, s.light_desc + 4, s.light_desc), s.light_desc + 4); }, "does not end"},
      {"an additive shape set", Kind::Stage, [&] { return half(stage, s.shape_set, 3); }, "averaged kind"},
      {"a shape set without a shape", Kind::Stage, [&] { return half(stage, s.shape_set + 2, 0); }, "shape count"},
      {"more shape vertices than the buffer", Kind::Stage, [&] { return word(stage, s.shape_set + 4, 2001); }, "buffer holds"},
      {"a shape vertex its set does not have", Kind::Stage, [&] { return byte(stage, s.shape_list + 4, 3); }, "does not have"},
      {"a shape index past its array", Kind::Stage, [&] { return with(stage, [&](Bytes& f) {
         const uint32_t lists = get32(f, 0x20 + s.shape_set + 0x0C); f[0x20 + get32(f, 0x20 + lists) + 1] = 0xFF;
         put16(f, 0x20 + get32(f, 0x20 + s.shape_set + 8) + 0x12, 0xFFFF); }); }, "largest index"},
      {"a shape animation over a mesh that is no shape mesh", Kind::Stage, [&] { return half(stage, s.shape_pobj + 0x0C, 0x8000); }, ""},
      {"a spline's point count", Kind::Stage, [&] { return half(stage, s.spline + 2, 1); }, "point count"},
      {"a spline's points past the file", Kind::Stage, [&] { return half(stage, s.spline + 2, 1024); }, "runs past the file"},
      {"a joint animation tree that loops", Kind::Stage, [&] { return listed(word(stage, s.animjoint + 4, s.animjoint), s.animjoint + 4); }, "reached twice"},
      {"the quake model without its animations", Kind::Stage, [&] { return with(stage, [&](Bytes& f) {
         const Layout l = layout_of(f); const uint32_t quake = get32(f, l.table + 4 * 8); put32(f, 0x20 + quake + 4, 0); f = unlisted(f, quake + 4); }); }, "quake model"},
      {"a listed material past the file", Kind::Stage, [&] { return with(stage, [&](Bytes& f) { put32(f, 0x20 + get32(f, 0x20 + s.head + 0x28), stage_data - 4); }); }, "listed material"},
  };
  // The second reading must find these wrong by itself (it is what an accepted input is held against);
  // the others the check refuses by a limit or a rule of its own that the game's reads do not show.
  static const char* const kSecondReading[] = {
      "child not listed", "an instance joint", "a constraint", "a particle list", "no material", "no colors", "blending flags",
      "texture map 8", "repeat zero", "no image", "image format", "image larger than its bytes", "a color-index image without a palette",
      "palette entries past the file", "no vertex descriptors", "an attribute GX does not have", "an index past its array",
      "a stride that carries an index past the file", "an 8-bit index past its array", "a display list past the file",
      "a register load in a display list", "a call in a display list", "another vertex format", "an unknown mesh type",
      "an envelope joint outside its tree", "an envelope without a joint", "an envelope joint not listed",
      "a blended joint without a bind matrix", "a rigid mesh bound to no joint", "a texture animation list that loops",
      "a track's keys past the file", "a stage point past the game's table", "a stage point below zero", "a point table past the file",
      "a model count past the file", "a collision joint the stage does not have", "collision links and none", "a camera's projection",
      "a light without a descriptor", "a point light without attenuation", "a light list that does not end", "an additive shape set",
      "a shape set without a shape", "more shape vertices than the buffer", "a shape index past its array",
      "a shape animation over a mesh that is no shape mesh", "the quake model without its animations"};
  size_t second = 0;
  for (const Case& one_case : cases) {
    const Bytes file = one_case.make();
    const auto verdict = host::model_check::check(one_case.kind, file);
    expect(!verdict.ok, std::string(one_case.name) + ": refused");
    if (!verdict.ok && *one_case.reason)
      expect(verdict.reason.find(one_case.reason) != std::string::npos,
             std::string(one_case.name) + ": reason \"" + verdict.reason + "\" lacks \"" + one_case.reason + "\"");
    const bool wrong = !Shadow(file, one_case.kind == Kind::Stage).run().empty();
    second += wrong;
    for (const char* name : kSecondReading)
      if (!std::strcmp(name, one_case.name)) expect(wrong, std::string(one_case.name) + ": the second reading finds it too");
  }
  std::printf("%zu known changes, each refused; the second reading alone finds %zu of them wrong\n", cases.size(), second);

  // What the check takes as it is: values the game never follows or reads as nothing.
  {
    expect(host::model_check::check(Kind::Costume, word(costume, c.dobj, 0x12345678)).ok, "a display object's name is never followed");
    expect(host::model_check::check(Kind::Costume, byte(costume, c.track + 0x0C, 0)).ok, "a track of kind 0 sets nothing");
    expect(host::model_check::check(Kind::Costume, word(costume, c.joint2 + 0x14, 0x7FC00000)).ok, "a rest pose is a number the game only computes with");
    Bytes labelled = costume;
    labelled.push_back('x'); labelled.push_back(0);
    put32(labelled, 0, (uint32_t)labelled.size());
    expect(host::model_check::check(Kind::Costume, labelled).ok, "bytes after the last symbol are not read");
  }
  // The verdict is worked out once per content.
  {
    uint64_t checked0 = 0, remembered0 = 0, checked1 = 0, remembered1 = 0;
    host::model_check::usable_counts(&checked0, &remembered0);
    std::string why;
    const Bytes broken = word(costume, c.tobj + 8, 8);
    expect(host::model_check::usable(Kind::Costume, costume, &why) && host::model_check::usable(Kind::Costume, costume, &why) &&
               !host::model_check::usable(Kind::Costume, broken, &why) && !host::model_check::usable(Kind::Costume, broken, &why) &&
               why.find("texture map") != std::string::npos,
           "the remembered verdicts are the checked ones");
    expect(!host::model_check::usable(Kind::Stage, costume, &why), "a verdict is kept by kind");
    host::model_check::usable_counts(&checked1, &remembered1);
    expect(checked1 - checked0 == 3 && remembered1 - remembered0 == 2, "two files and a kind are checked once each, the repeats remembered");
  }
  // Two descriptors share a complete CMPR image too wide for GX. Use solid red tiles
  // with a blue right half to catch wrapping or cropping the width instead of scaling.
  {
    Dat d;
    Parts p;
    d.alloc(0x20);
    d.root(make_model(d, p), "PlyMario5K_Share_joint");
    d.root(make_matanim(d, p), "PlyMario5K_Share_matanim_joint");
    const uint32_t pixels = d.alloc(296 * 108 * 32, 32);
    for (uint32_t i = 0; i < 296 * 108 * 32; i += 8)
      d.half(pixels + i, i / 32 % 296 < 148 ? 0xf800 : 0x001f);
    d.word(p.image, pixels);
    d.word(p.image + 4, (2368u << 16) | 857);
    d.word(p.image2, pixels);
    d.word(p.image2 + 4, (2368u << 16) | 857);
    d.word(p.image2 + 8, 14);
    const Bytes large = d.build();
    expect(!host::model_check::check(Kind::Costume, large).ok, "GX cannot take the original image");
    const auto vs = host::skins::wearer_form(costume, large, "PlMrNr.dat", false);
    const auto direct = host::skins::wearer_form(costume, large, "PlMrNr.dat", true);
    const auto peer = host::skins::costume_served_form(costume, large, "PlMrNr.dat", host::skins::peer_skin_policy());
    expect(vs.ok && direct.ok && peer.ok && vs.bytes == direct.bytes && direct.bytes == peer.bytes,
           "a complete wide texture works offline and on both machines (" + direct.reason + ")");
    if (direct.ok) {
      const auto& b = direct.bytes;
      expect(b.size() == large.size() && host::model_check::check(Kind::Costume, b).ok && Shadow(b, false).run().empty() &&
                 host::skins::skeleton_identical(costume, b, nullptr), "converted skin fits and keeps retail bones");
      const uint32_t dims = get32(b, 0x24 + p.image);
      expect(dims == get32(b, 0x24 + p.image2) && (dims >> 16) <= 1024 && (dims & 65535) <= 1024,
             "both descriptors fit GX");
      std::vector<uint8_t> rgba;
      gx::decode_texture(b.data() + 0x20 + pixels, dims >> 16, dims & 65535, get32(b, 0x28 + p.image), nullptr, 0, rgba);
      expect(!rgba.empty() && rgba[0] == 255 && rgba[2] == 0 && rgba[rgba.size() - 4] == 0 && rgba[rgba.size() - 2] == 255,
             "the full image from red to blue is visible");
    }
    const auto truncated = word(large, p.image, pixels + 32);
    expect(!host::skins::wearer_form(costume, truncated, "PlMrNr.dat", false).ok, "missing final source tile is refused");
    expect(!host::skins::wearer_form(costume, word(large, p.image2 + 12, 1), "PlMrNr.dat", true).ok,
           "a shared image with mip levels cannot be converted as one flat texture");
    d.ptr(pixels, p.joint1);
    expect(!host::skins::wearer_form(costume, d.build(), "PlMrNr.dat", true).ok,
           "texture conversion cannot overwrite a relocated pointer");
    expect(!host::skins::wearer_form(costume, byte(large, p.list + 27, 0x40), "PlMrNr.dat", true).ok,
           "a wide texture never excuses an unsafe display list");
  }
  // The later stages refuse a file the check refuses, and serve one it passes as before.
  {
    const auto served = host::skins::costume_served_form(costume, costume, "PlMrNr.dat", host::skins::peer_skin_policy());
    expect(served.ok && served.bytes == costume, "the made costume is served as itself (" + served.reason + ")");
    const Bytes broken = byte(costume, c.list + 27, 0x40);
    const auto refused = host::skins::costume_served_form(costume, broken, "PlMrNr.dat", host::skins::peer_skin_policy());
    expect(!refused.ok && refused.reason.find("not a draw command") != std::string::npos, "the served form refuses a display list with a call (" + refused.reason + ")");
    const auto offline = host::skins::costume_offline_form(costume, broken, "PlMrNr.dat");
    expect(!offline.ok && offline.bytes.empty(), "the offline form refuses it as well (" + offline.reason + ")");
    const auto wearer = host::skins::wearer_form(costume, broken, "PlMrNr.dat", false);
    expect(!wearer.ok, "and so does the wearer's offline form");
    std::string why;
    expect(!host::cosmetics::testing::costume_structure_safe(broken, &costume, &why) && host::cosmetics::testing::costume_structure_safe(costume, &costume, &why),
           "the catalog's structure rule for a costume includes the check");
    expect(!host::cosmetics::testing::stage_structure_safe(half(stage, s.pairs + 2, 300), &why) && why.find("261") != std::string::npos &&
               host::cosmetics::testing::stage_structure_safe(stage, &why),
           "the catalog's structure rule for a stage includes the check (" + why + ")");
  }
}

// --forms <folder of the disc's files> <folder of skins>: every skin that the disc has a file for
// (a costume by its symbols' slot, a stage by the file name's first part, "GrNBa__anything.dat"),
// through the check and the form it would be served in. A report for a person, not a test.
int forms_report(const std::string& disc_folder, const std::string& skins_folder) {
  std::map<std::string, Bytes> disc;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(fs::u8path(disc_folder), ec))
    if (entry.is_regular_file(ec)) disc[lower(entry.path().filename().string())] = read_file(entry.path());
  std::vector<fs::path> paths;
  for (const auto& entry : fs::recursive_directory_iterator(fs::u8path(skins_folder), ec)) {
    const std::string ext = lower(entry.path().extension().string());
    if (entry.is_regular_file(ec) && (ext == ".dat" || ext == ".usd")) paths.push_back(entry.path());
  }
  std::sort(paths.begin(), paths.end());
  std::map<std::string, int> costume_counts, stage_counts;
  for (const auto& path : paths) {
    const Bytes skin = read_file(path);
    const std::string name = path.filename().string();
    if (holds(skin, "_Share_joint")) {
      const auto identity = host::cosmetics::testing::inspect_dat(skin);
      const auto verdict = host::model_check::check(Kind::Costume, skin);
      if (!verdict.ok) { ++costume_counts["refused by the structure check"]; std::printf("costume\t%s\tREFUSED\t%s\n", name.c_str(), verdict.reason.c_str()); continue; }
      if (!identity.ok || !disc.count(lower(identity.target_path))) { ++costume_counts["passes the check; no retail slot to serve it in"]; continue; }
      const Bytes& retail = disc[lower(identity.target_path)];
      const auto online = host::skins::costume_served_form(retail, skin, identity.target_path, host::skins::peer_skin_policy());
      const auto offline = host::skins::costume_offline_form(retail, skin, identity.target_path);
      ++costume_counts[std::string("passes the check; online ") + (online.ok ? "served" : "the retail costume") + ", offline " +
                       (offline.ok ? "served" : "refused")];
      if (!offline.ok) std::printf("costume\t%s\toffline refused\t%s\n", name.c_str(), offline.reason.c_str());
    } else if (holds(skin, "map_head")) {
      const auto verdict = host::model_check::check(Kind::Stage, skin);
      if (!verdict.ok) { ++stage_counts["refused by the structure check"]; std::printf("stage\t%s\tREFUSED\t%s\n", name.c_str(), verdict.reason.c_str()); continue; }
      const std::string stem = lower(name.substr(0, name.find("__")));
      const std::string base = stem.find('.') == std::string::npos ? stem : stem.substr(0, stem.find('.'));
      const Bytes* clean = disc.count(base + ".dat") ? &disc[base + ".dat"] : disc.count(base + ".usd") ? &disc[base + ".usd"] : nullptr;
      if (!clean) { ++stage_counts["passes the check; no disc file of that name"]; continue; }
      std::string why;
      if (!host::cosmetics::testing::stage_structure_safe(skin, &why)) { ++stage_counts["passes the check; the importer's stage rule refuses it"]; continue; }
      Bytes online;
      const bool served = host::cosmetics::stage_online_form(*clean, skin, &online, &why, base + ".dat");
      const std::string kind = !served ? "no online form (the original stage online)"
                               : online.empty() ? "online as it is" : why.rfind("the skin with", 0) == 0 ? "online with the original's values" : "online drawn over the original";
      ++stage_counts["passes the check; " + kind];
      if (!served && why.find("drawn over the original: ") != std::string::npos)
        std::printf("stage\t%s\tno online form\t%s\n", name.c_str(), why.substr(why.find("drawn over the original: ")).c_str());
    }
  }
  for (const auto& c : costume_counts) std::printf("costumes: %5d  %s\n", c.second, c.first.c_str());
  for (const auto& c : stage_counts) std::printf("stages:   %5d  %s\n", c.second, c.first.c_str());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<Source> sources;
  uint64_t seed = 0x5EED2026;
  double seconds = 0;
  uint64_t inputs = 60000;
  bool real = false;
  std::string iso, keep, keep_slot;
  uint32_t keep_count = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto value = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (arg == "--real") real = true;
    else if (arg == "--iso") iso = value();
    else if (arg == "--seed") seed = std::strtoull(value().c_str(), nullptr, 0);
    else if (arg == "--seconds") seconds = std::atof(value().c_str());
    else if (arg == "--inputs") inputs = std::strtoull(value().c_str(), nullptr, 0);
    else if (arg == "--costumes") add_folder(sources, value(), Kind::Costume);
    else if (arg == "--stages") add_folder(sources, value(), Kind::Stage);
    else if (arg == "--keep") { keep = value(); keep_count = (uint32_t)std::atoi(value().c_str()); }
    else if (arg == "--keep-slot") keep_slot = value();
    else if (arg == "--forms") { const std::string disc = value(); return forms_report(disc, value()); }
    else { std::fprintf(stderr, "unknown option %s\n", arg.c_str()); return 2; }
  }
  if (real && iso.empty()) {
    const char* env = std::getenv("MELEE_TEST_ISO");
    if (!env || !*env) { std::puts("skipped: MELEE_TEST_ISO does not name the disc"); return 77; }
    iso = env;
  }
  known_cases();
  material_texture_limit();

  add_source(sources, "made costume", Kind::Costume, make_costume());
  add_source(sources, "made stage", Kind::Stage, make_stage());
  if (!iso.empty() && !add_disc(sources, iso)) {
    std::fprintf(stderr, "cannot read the costume and stage files of %s\n", iso.c_str());
    return 2;
  }
  size_t largest = 0, costumes = 0, stages = 0;
  for (const Source& s : sources) { largest = std::max(largest, s.bytes.size()); (s.kind == Kind::Costume ? costumes : stages) += 1; }
  GuardedCopy guard(largest + (1u << 16));
  Totals totals;

  // Every file as it is: it passes the check, the second reading agrees, a costume is served as itself.
  for (const Source& s : sources)
    if (!one(s, s.bytes, "as it is", guard, totals, true, true)) ++failures;
  const uint64_t bases = totals.tried;
  std::printf("%zu costume and %zu stage files as they are: %llu pass\n", costumes, stages, (unsigned long long)totals.accepted);

  std::vector<const Bytes*> costume_files, stage_files;
  for (const Source& s : sources) (s.kind == Kind::Costume ? costume_files : stage_files).push_back(&s.bytes);
  Rng rng(seed);
  const auto start = std::chrono::steady_clock::now();
  auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  std::error_code ec;
  if (!keep.empty()) fs::create_directories(fs::u8path(keep), ec);
  uint64_t round = 0, findings = 0;
  double next_report = 60;
  while (seconds > 0 ? elapsed() < seconds : round < inputs) {
    // The files made here are small: they take most of a short run's inputs, and one in four of a long one's.
    const Source* picked = nullptr;
    if (!keep_slot.empty() && totals.kept < keep_count && rng.chance(2))
      for (const Source& candidate : sources)
        if (candidate.slot == keep_slot && candidate.bytes.size() > (64u << 10)) picked = &candidate;
    const Source& s = picked ? *picked
                             : sources.size() > 2 && !rng.chance(4) ? sources[2 + rng.below((uint32_t)sources.size() - 2)]
                                                                    : sources[rng.below(2)];
    std::string what;
    const Bytes input = changed(s.bytes, s.layout, rng, s.kind == Kind::Costume ? costume_files : stage_files, &what);
    ++round;
    if (input == s.bytes) { ++totals.unchanged; continue; }
    // The later stages: on every accepted change of a small file, on one in eight of a large one.
    // A file that may be kept for a load in the game goes through the later stages: only one the peer
    // rule serves is kept (the game's test hook serves by that rule).
    const bool keeping = keep_count && totals.kept < keep_count && s.kind == Kind::Costume && !s.slot.empty() &&
                         s.bytes.size() > (64u << 10) && (keep_slot.empty() || s.slot == keep_slot);
    const bool later = keeping || s.bytes.size() < (64u << 10) || rng.chance(8);
    bool served = false;
    if (!one(s, input, "seed " + std::to_string(seed) + " input " + std::to_string(round) + ": " + what, guard, totals, later, false, &served)) {
      ++failures;
      if (++findings >= 40) { std::fprintf(stderr, "stopping after 40 findings\n"); break; }
    } else if (keeping && served) {
      // For a load in the game: named for its slot, so the game's own port can be handed it.
      const fs::path path = fs::u8path(keep) / (std::to_string(totals.kept) + "_" + s.slot);
      std::ofstream out(path, std::ios::binary);
      out.write((const char*)input.data(), (std::streamsize)input.size());
      ++totals.kept;
    }
    if (seconds > 0 && elapsed() >= next_report) {
      std::printf("  %.0f s: %llu inputs, %llu accepted, %llu refused\n", elapsed(), (unsigned long long)(totals.tried - bases),
                  (unsigned long long)(totals.accepted - bases), (unsigned long long)totals.refused);
      std::fflush(stdout);
      next_report += 60;
    }
  }
  const uint64_t tried = totals.tried - bases, accepted = totals.accepted - bases;
  std::printf("seed %llu, %.1f s: %llu changed inputs tried (%llu more came out unchanged), %llu accepted, %llu refused\n",
              (unsigned long long)seed, elapsed(), (unsigned long long)tried, (unsigned long long)totals.unchanged,
              (unsigned long long)accepted, (unsigned long long)totals.refused);
  std::printf("accepted inputs: served by the peer rule %llu, by the offline rule %llu, stage forms %llu; the peer rule refused %llu of those tried\n",
              (unsigned long long)totals.served, (unsigned long long)totals.offline_served, (unsigned long long)totals.stage_forms,
              (unsigned long long)totals.later_refused_form);
  std::printf("faults in the check %llu; accepted and wrong by the second reading %llu; faults in a later stage %llu; served and then refused %llu\n",
              (unsigned long long)totals.check_faults, (unsigned long long)totals.shadow_violations, (unsigned long long)totals.later_faults,
              (unsigned long long)totals.served_refused_by_check);
  if (totals.kept) std::printf("%llu accepted costumes kept in %s\n", (unsigned long long)totals.kept, keep.c_str());
  std::vector<std::pair<uint64_t, std::string>> reasons;
  for (const auto& r : totals.reasons) reasons.emplace_back(r.second, r.first);
  std::sort(reasons.rbegin(), reasons.rend());
  std::printf("%zu kinds of refusal; the most frequent:\n", reasons.size());
  for (size_t i = 0; i < reasons.size() && i < 12; ++i) std::printf("  %8llu  %s\n", (unsigned long long)reasons[i].first, reasons[i].second.c_str());
  if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
  std::puts("model check: nothing accepted went wrong");
  return 0;
}
