// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#if defined(MU_TEST_RENDERER_HOST)
#include "host_diagnostics.h"
#include "border_art.h"

#include <cstdarg>
#include <cstdio>
#include <stdexcept>

// These renderer tests own their HWND and do not link the game host, media or shader presets.
namespace host {
void log(const char* fmt, ...) { va_list args; va_start(args, fmt); std::vprintf(fmt, args); va_end(args); std::puts(""); }
[[noreturn]] void die(const char* fmt, ...) {
  char buf[1024]; va_list args; va_start(args, fmt); std::vsnprintf(buf, sizeof buf, fmt, args); va_end(args);
  throw std::runtime_error(buf);
}
bool restart_after_device_loss(const char*, bool (*)()) { return false; }
bool window_take_fullscreen_toggle() { return false; }
bool exit_requested() { return false; }
bool window_take_activation() { return false; }
void window_set_fullscreen(bool) {}
bool window_is_fullscreen() { return false; }
void window_client_size(int* w, int* h) { if (w) *w = 640; if (h) *h = 480; }
void window_set_title(const wchar_t*) {}
void loading_show(const wchar_t*, size_t, size_t) {}
double now_seconds() { return 0.0; }
void loading_close() {}
void log_memory() {}
void startup_first_frame() {}
int lagtest_flash_mode() { return 0; }
int lagtest_flash_report_fill(double* since) { if (since) *since = 0; return -1; }
}
namespace slippi { void request_widescreen(float) {} }
namespace gx {
void set_hud_scales(int, int, bool) {}
void set_fod_reflections(bool) {}
void set_css_background_free(bool) {}
void set_player_tags_always(bool) {}
void set_arcade_display(ArcadeSource, uint32_t) {}
void set_presented_test_fill(int) {}
void arcade_debug(const Frame&, const MatchSceneFilter&) {}
int8_t& arcade_backdrop_skip_slot(const Frame&, size_t) { static int8_t slot; slot = -1; return slot; }
}
namespace gecko { bool option_pal_stock_icons = false; }
namespace gx::border_art {
void report_backend_failure(const std::string&) {}
void set_border(const std::string&) {}
CssLayer css_layer(const gx::Frame&, bool) { return {}; }
std::shared_ptr<const Frame> border_frame(bool*) { return {}; }
}
#elif defined(MU_TEST_SOURCE_DISC)
#include "source_host_internal.h"

namespace source_port::host_internal {
std::vector<FstFile> g_fst;
std::vector<uint8_t> g_fst_raw;
std::unordered_map<int32_t, int32_t> g_cosmetic_alias;
bool g_slippi_menus_requested, g_slippi_menus;
bool g_replaying;
std::unique_ptr<Slippi::SlippiGame> g_replay;
int g_online_test_mode = -1;
std::vector<SystemFile> g_system_files;
uint32_t g_named_content_next = kNamedContentBase;

bool read_cosmetic(uint32_t, void*, uint32_t, bool*) { return false; }
bool read_roster_file(uint32_t, void*, uint32_t, bool*) { return false; }
bool read_training_file(uint32_t, void*, uint32_t, bool*) { return false; }
bool te_host_feature(uint32_t) { return false; }
uint32_t read_be32(const uint8_t* p) { return be32(p); }
void note_disc_load(void*, uint32_t, uint32_t) {}
}  // namespace source_port::host_internal

// Compile the real publication, resolver, and read dispatch with a controllable mounted disc.
#define disc_find_file fixture_disc_find_file
#define disc_read fixture_disc_read
#include "../app/source_host_content.cpp"
#include "../app/source_host_disc.cpp"
#undef disc_read
#undef disc_find_file

#else
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#if defined(MU_TEST_MISSING_DISC)
#include "host_disc.h"

namespace host {
DiscFileResult disc_find_file(const std::string&, uint32_t*, uint32_t*) { return DiscFileResult::Missing; }
bool disc_read(uint32_t, void*, uint32_t) { return false; }
}
#endif

namespace test_fixture {
using Bytes = std::vector<uint8_t>;

inline uint32_t get32(const Bytes& v, size_t at) {
  return (uint32_t)v[at] << 24 | (uint32_t)v[at + 1] << 16 | (uint32_t)v[at + 2] << 8 | v[at + 3];
}
inline void put32(Bytes& v, size_t at, uint32_t x) {
  v[at] = (uint8_t)(x >> 24); v[at + 1] = (uint8_t)(x >> 16); v[at + 2] = (uint8_t)(x >> 8); v[at + 3] = (uint8_t)x;
}
inline void put16(Bytes& v, size_t at, uint32_t x) { v[at] = (uint8_t)(x >> 8); v[at + 1] = (uint8_t)x; }
inline uint32_t bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// An HSD archive under construction: a data block, its relocations and its roots.
struct Dat {
  Bytes data;
  std::vector<uint32_t> relocs;
  std::vector<std::pair<uint32_t, std::string>> roots;
  uint32_t alloc(uint32_t size, uint32_t align = 4) {
    data.resize((data.size() + align - 1) / align * align, 0);
    const uint32_t at = (uint32_t)data.size();
    data.resize(data.size() + ((size + 3) & ~3u), 0);
    return at;
  }
  void word(uint32_t at, uint32_t value) { put32(data, at, value); }
  void half(uint32_t at, uint32_t value) { put16(data, at, value); }
  void real(uint32_t at, float value) { put32(data, at, bits(value)); }
  void ptr(uint32_t field, uint32_t target) { put32(data, field, target); relocs.push_back(field); }
  void root(uint32_t at, const std::string& name) { roots.emplace_back(at, name); }
  Bytes build() const {
    Bytes out(0x20, 0);
    out.insert(out.end(), data.begin(), data.end());
    for (uint32_t r : relocs) { out.resize(out.size() + 4); put32(out, out.size() - 4, r); }
    std::string strings;
    for (const auto& r : roots) {
      out.resize(out.size() + 8);
      put32(out, out.size() - 8, r.first);
      put32(out, out.size() - 4, (uint32_t)strings.size());
      strings += r.second; strings.push_back('\0');
    }
    out.insert(out.end(), strings.begin(), strings.end());
    put32(out, 0, (uint32_t)out.size());
    put32(out, 4, (uint32_t)data.size());
    put32(out, 8, (uint32_t)relocs.size());
    put32(out, 12, (uint32_t)roots.size());
    return out;
  }
};

constexpr float kPi = 3.14159265f;

// A joint: flags, then the rest pose (rotation, scale 1, translation), a bind matrix unless `unbound`.
inline uint32_t joint(Dat& d, uint32_t flags, float rx, float ty, bool unbound = false) {
  const uint32_t j = d.alloc(0x40);
  d.word(j + 4, flags);
  d.word(j + 0x14, bits(rx));
  d.word(j + 0x20, bits(1)); d.word(j + 0x24, bits(1)); d.word(j + 0x28, bits(1));
  d.word(j + 0x30, bits(ty));
  if (!unbound) { const uint32_t m = d.alloc(0x30); d.ptr(j + 0x38, m); }
  return j;
}
// A joint's rest rotation, all three angles (HSD's order: R = Rz * Ry * Rx).
inline void rotation(Dat& d, uint32_t j, float rx, float ry, float rz) {
  d.word(j + 0x14, bits(rx)); d.word(j + 0x18, bits(ry)); d.word(j + 0x1C, bits(rz));
}

struct Options {
  std::string fighter = "Fox", colour = "Gr";   // the symbols' slot
  float rest_delta = 0;                         // added to joint 2's translation
  bool cut = false;                             // the last leaf is missing
  bool extra_joint = false;                     // one more joint, under the last leaf (last in the game's order)
  float chain_delta = 0;                        // added to joint 4's rest rotation and translation (a physics chain's tip)
  bool reshape = false;                         // joint 3 hangs under joint 2 instead of beside it
  bool extra_skeleton_root = false, extra_data_root = false, extra_matanim_root = false;
  bool constraint = false, unbound_envelope = false, odd_flags = false;
  uint32_t joint2_flags = 0;                    // joint 2's flags when not odd_flags (a quaternion, an IK type)
  // Joints 2 and 3 rotated as two of Mario's bones are (Sunshine Mario, post 16086, joints 42 and 30):
  // 1 retail's angles; 2 the same rotations as that skin's model tool wrote them (joint 3's Z -pi as
  // pi; joint 2's X folded into Z at Y = -pi/2, where only X + Z counts), each past the tolerance.
  int euler = 0;
  bool particle_joint = false;                  // joint 3 a particle joint (0x20, a visual flag) with a particle list
  int dobjs = 2;                                // display objects on joint 1
  bool hat = false;                             // Jigglypuff's hat root
  bool hat_reshaped = false;
  uint8_t texture = 0x11;                       // a byte of "texture" data, to tell skins apart
  std::string class_name;                       // joint 2's class name (+0x00, a pointer to text); "" none
  uint32_t class_raw = 0;                       // joint 2's +0x00 as a value no relocation lists
  std::string also_colour;                      // a second Share joint root, for this colour, on the same tree
  std::string odd_share_root;                   // one more root of this name (ending in _Share_joint), on joint 3
  bool literal_colour = false;                  // the symbols spell `colour` as given ("Nr" too)
};

// Root (0) -> 1 -> {2, 3 beside it} -> 4 under 3; a matanim root; a few texture bytes.
inline std::vector<uint8_t> costume(const Options& o) {
  Dat d;
  const uint32_t texture = d.alloc(0x20);
  for (uint32_t i = 0; i < 0x20; ++i) d.data[texture + i] = (uint8_t)(o.texture + i);
  const uint32_t j0 = joint(d, 0x2, 0, 0), j1 = joint(d, 0x0, 0.25f, 1),
                 j2 = joint(d, o.odd_flags ? 0x8000 : o.joint2_flags, 0, 2 + o.rest_delta);   // 0x8000: IK flipped, not a visual flag
  d.ptr(j0 + 0x08, j1);
  d.ptr(j1 + 0x08, j2);
  const uint32_t j3 = joint(d, 0, 0.5f, 3);
  if (o.euler == 1) { rotation(d, j2, -0.0228f, -kPi / 2, 3.1503f); rotation(d, j3, -kPi / 2, 0, -kPi); }
  if (o.euler == 2) { rotation(d, j2, 0, -kPi / 2, 3.1275f); rotation(d, j3, -kPi / 2, -0.0f, kPi); }
  if (o.reshape) d.ptr(j2 + 0x08, j3); else d.ptr(j2 + 0x0C, j3);
  if (!o.cut) {
    const uint32_t j4 = joint(d, 0, o.chain_delta, 4 + o.chain_delta);
    d.ptr(j3 + 0x08, j4);
    if (o.extra_joint) { const uint32_t j5 = joint(d, 0, 0, 5); d.ptr(j4 + 0x08, j5); }
  }
  if (o.constraint) { const uint32_t robj = d.alloc(0x10); d.ptr(j3 + 0x3C, robj); }
  if (!o.class_name.empty()) {
    const uint32_t text = d.alloc((uint32_t)o.class_name.size() + 1);
    std::memcpy(&d.data[text], o.class_name.c_str(), o.class_name.size() + 1);
    d.ptr(j2, text);
  } else if (o.class_raw) {
    d.word(j2, o.class_raw);
  }
  if (o.particle_joint) {
    d.word(j3 + 4, 0x20);
    const uint32_t list = d.alloc(0x10);
    d.ptr(j3 + 0x10, list);
  }
  // Display objects on joint 1: DObj { name, next, mobj, pobj }.
  uint32_t previous = 0;
  for (int i = 0; i < o.dobjs; ++i) {
    const uint32_t dobj = d.alloc(0x10);
    if (i == 0) d.ptr(j1 + 0x10, dobj); else d.ptr(previous + 0x04, dobj);
    previous = dobj;
    // Its material (MObj { name, render mode, texture, colors, .. }) and the colors: the game sets a
    // display object's material up before it draws, so a costume has one on each (model_check.h).
    const uint32_t mobj = d.alloc(0x18), colors = d.alloc(0x14);
    d.ptr(dobj + 0x08, mobj);
    d.ptr(mobj + 0x0C, colors);
    if (i == 0 && o.unbound_envelope) {
      // An envelope mesh blending joint 4's sibling-less leaf and an unbound joint.
      const uint32_t pobj = d.alloc(0x18);
      d.ptr(dobj + 0x0C, pobj);
      d.data[pobj + 0x0C] = 0x20;   // envelope type (0x2000)
      const uint32_t list = d.alloc(8), weights = d.alloc(24);
      d.ptr(pobj + 0x14, list);
      d.ptr(list, weights);
      const uint32_t loose = joint(d, 0, 0, 0, true);
      d.ptr(weights, j2); d.word(weights + 4, bits(0.5f));
      d.ptr(weights + 8, loose); d.word(weights + 12, bits(0.5f));
    }
  }
  const std::string colour = o.colour == "Nr" && !o.literal_colour ? "" : o.colour;
  d.root(j0, "Ply" + o.fighter + "5K" + colour + "_Share_joint");
  if (!o.also_colour.empty()) d.root(j0, "Ply" + o.fighter + "5K" + (o.also_colour == "Nr" ? "" : o.also_colour) + "_Share_joint");
  if (!o.odd_share_root.empty()) d.root(j3, o.odd_share_root);
  const uint32_t matanim = d.alloc(0x20);
  d.root(matanim, "Ply" + o.fighter + "5K" + colour + "_Share_matanim_joint");
  if (o.hat) {
    const uint32_t h0 = joint(d, 0x2, 0, 0), h1 = joint(d, 0, 0, 0.75f);
    if (o.hat_reshaped) d.ptr(h0 + 0x0C, h1); else d.ptr(h0 + 0x08, h1);
    d.root(h0, "Ply" + o.fighter + colour + "Hat_TopN_joint");
  }
  if (o.extra_skeleton_root) d.root(j3, "Ply" + o.fighter + "5K" + colour + "_Extra_joint");
  if (o.extra_data_root) { const uint32_t mex = d.alloc(0x10); d.root(mex, "mexCostume"); }
  if (o.extra_matanim_root) d.root(matanim, "Ply" + o.fighter + "5K" + colour + "_SharX_matanim_joint");
  return d.build();
}

}  // namespace test_fixture
#endif
