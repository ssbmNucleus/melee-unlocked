// Frame recording at Backend::submit_frame. The file is the draw input (vertices, draws, textures,
// copies), not a picture: a replay submits the same Frame to another backend with no game running.
//
// Little-endian. Magic "MUF1", version 1, 2 or 3.
//   u32 version, vertex_count, segment_count, draw_count, copy_count, command_count, texture_count
//   u64 sequence
//   u32 source_retrace, source_match_frame
//   u8 scene_major, scene_minor, test_fill, name_count
//   f32 widescreen_aspect (versions 2 and 3)
//   vertices: vertex_count * 108 bytes (Vertex)
//   segments: u32 first_vertex, vertex_count, primitive
//   textures: u32 image_bytes, palette_bytes, u64 hash, then those bytes
//   draws: see write_draw. Texture slots are indexes into textures, or 0xFFFFFFFF when unused.
//   copies: the EfbCopy fields, bools as u8
//   commands: u32 kind, index
//   names: name_count times (u32 length, bytes), only when the frame carried player names
// Authored poses, pipeline cache pointers and tick timing are not draw input and are left out.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "frame_record.h"
#include "host.h"
#include "render_options.h"
#include "test_env.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace gx::frame_record {
namespace {

constexpr uint32_t kRetailVersion = 1;
constexpr uint32_t kWidescreenVersion = 2;
constexpr uint32_t kTintVersion = 3;
constexpr uint32_t kNoTexture = 0xFFFFFFFFu;
constexpr size_t kMaxVertices = 2u << 20;
constexpr size_t kMaxDraws = 100000;
constexpr size_t kMaxTextures = 100000;
constexpr size_t kMaxTextureBytes = 256u << 20;

struct Request {
  bool scene = false;
  uint32_t presented = 0;
  uint32_t skip = 0;
  uint8_t major = 0, minor = 0;
  std::string path;
  bool done = false;
  bool entered = false;
  uint32_t entered_at = 0;
};

std::vector<Request>& requests() {
  static std::vector<Request> list;
  return list;
}
std::string& scene_directory() {
  static std::string dir;
  return dir;
}

class Writer {
 public:
  void u8(uint8_t v) { buf_.push_back(v); }
  void u32(uint32_t v) { uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}; bytes(b, 4); }
  void u64(uint64_t v) { u32(uint32_t(v)); u32(uint32_t(v >> 32)); }
  void i32(int32_t v) { u32(uint32_t(v)); }
  void f32(float v) { uint32_t u; std::memcpy(&u, &v, 4); u32(u); }
  void bytes(const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    buf_.insert(buf_.end(), b, b + n);
  }
  const std::vector<uint8_t>& data() const { return buf_; }
 private:
  std::vector<uint8_t> buf_;
};

class Reader {
 public:
  Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
  size_t left() const { return n_ - at_; }
  void need(size_t n) const {
    if (left() < n) throw std::runtime_error("frame record is truncated");
  }
  uint8_t u8() { need(1); return p_[at_++]; }
  uint32_t u32() { uint8_t b[4]; bytes(b, 4); return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24; }
  uint64_t u64() { uint64_t lo = u32(); return lo | uint64_t(u32()) << 32; }
  int32_t i32() { return int32_t(u32()); }
  float f32() { uint32_t u = u32(); float v; std::memcpy(&v, &u, 4); return v; }
  void bytes(void* out, size_t n) { need(n); std::memcpy(out, p_ + at_, n); at_ += n; }
  std::string str() {
    uint32_t n = u32();
    if (n > 1u << 20) throw std::runtime_error("frame record has a bad string");
    need(n);
    std::string s(reinterpret_cast<const char*>(p_ + at_), n);
    at_ += n;
    return s;
  }
 private:
  const uint8_t* p_;
  size_t n_, at_ = 0;
};

bool parse_number(std::string_view text, uint32_t* out) {
  if (text.empty()) return false;
  int base = 10;
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    base = 16;
    text.remove_prefix(2);
    if (text.empty()) return false;
  }
  uint32_t n = 0;
  for (char c : text) {
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (base == 16 && c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return false;
    if (n > (0xFFFFFFFFu - uint32_t(d)) / uint32_t(base)) return false;
    n = n * uint32_t(base) + uint32_t(d);
  }
  *out = n;
  return true;
}

bool parse_request(const char* spec, Request* out, std::string* error) {
  if (!spec || !*spec) { *error = "--record-frame needs <frame:file> or scene:<major>:<minor>:<file>"; return false; }
  std::string_view s(spec);
  Request req;
  if (s.size() >= 6 && s.substr(0, 6) == "scene:") {
    s.remove_prefix(6);
    const size_t major_end = s.find(':');
    if (major_end == std::string_view::npos) { *error = "--record-frame scene spec needs scene:<major>:<minor>:<file>"; return false; }
    std::string_view rest = s.substr(major_end + 1);
    const size_t minor_end = rest.find(':');
    if (minor_end == std::string_view::npos || minor_end + 1 >= rest.size()) {
      *error = "--record-frame scene spec needs scene:<major>:<minor>:<file>";
      return false;
    }
    std::string_view minor_text = rest.substr(0, minor_end);
    std::string_view skip_text;
    const size_t at = minor_text.find('@');
    if (at != std::string_view::npos) { skip_text = minor_text.substr(at + 1); minor_text = minor_text.substr(0, at); }
    uint32_t major = 0, minor = 0, skip = 0;
    if (!parse_number(s.substr(0, major_end), &major) || major > 0xFF ||
        !parse_number(minor_text, &minor) || minor > 0xFF ||
        (at != std::string_view::npos && !parse_number(skip_text, &skip))) {
      *error = "--record-frame scene major and minor must be 0..255";
      return false;
    }
    req.scene = true;
    req.major = uint8_t(major);
    req.minor = uint8_t(minor);
    req.skip = skip;
    req.path.assign(rest.substr(minor_end + 1));
  } else {
    size_t i = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    uint32_t presented = 0;
    if (i == 0 || i >= s.size() || s[i] != ':' || !parse_number(s.substr(0, i), &presented) || presented == 0 || i + 1 >= s.size()) {
      *error = "--record-frame needs <frame:file>, with frame starting at 1";
      return false;
    }
    req.presented = presented;
    req.path.assign(s.substr(i + 1));
  }
  *out = std::move(req);
  return true;
}

// Write, read and compare expand one field list. Viewport is stored, and not compared.
#define FR_W_U32(m) w.u32(rec.m);
#define FR_W_I32(m) w.i32(rec.m);
#define FR_W_U64(m) w.u64(rec.m);
#define FR_W_U8(m) w.u8(rec.m);
#define FR_W_FLAG(m) w.u8(uint8_t(rec.m));
#define FR_W_I16(m) w.i32(rec.m);
#define FR_W_F32(m) w.f32(rec.m);
#define FR_W_BLOB(m) w.bytes(rec.m, sizeof rec.m);
#define FR_R_U32(m) rec.m = r.u32();
#define FR_R_I32(m) rec.m = r.i32();
#define FR_R_U64(m) rec.m = r.u64();
#define FR_R_U8(m) rec.m = r.u8();
#define FR_R_FLAG(m) rec.m = r.u8() != 0;
#define FR_R_I16(m) rec.m = int16_t(r.i32());
#define FR_R_F32(m) rec.m = r.f32();
#define FR_R_BLOB(m) r.bytes(rec.m, sizeof rec.m);
#define FR_C_U32(m) && left.m == right.m
#define FR_C_I32(m) && left.m == right.m
#define FR_C_U64(m) && left.m == right.m
#define FR_C_U8(m) && left.m == right.m
#define FR_C_FLAG(m) && left.m == right.m
#define FR_C_I16(m) && left.m == right.m
#define FR_C_F32(m) && left.m == right.m
#define FR_C_BLOB(m) && bytes_equal(left.m, right.m, sizeof left.m)
#define DRAW_PRE(P) P##_U32(primitive) P##_U32(first_vertex) P##_U32(vertex_count) \
  P##_U32(first_segment) P##_U32(segment_count) P##_U32(components) P##_U32(matrix_index_a) P##_U32(matrix_index_b)
#define DRAW_VIEW(P) P##_I32(viewport_x) P##_I32(viewport_y) P##_I32(viewport_w) P##_I32(viewport_h)
#define DRAW_POST(P) P##_U64(identity) P##_U64(object_generation) P##_U8(owner_player) P##_U8(stage_map) \
  P##_FLAG(skinned) P##_FLAG(frustum_backdrop) P##_I16(rtx.material) P##_I16(rtx.light_set) P##_I16(rtx.camera) P##_U8(rtx.pass)
#define DRAW_STATE(P) P##_BLOB(posMatrices) P##_BLOB(normalMatrices) P##_BLOB(postMatrices) P##_BLOB(lights) \
  P##_BLOB(xf_regs) P##_BLOB(tev_colors) P##_BLOB(tev_kcolors) P##_BLOB(bp.reg)
#define TEX_FIELDS(P) P##_U32(addr) P##_U32(width) P##_U32(height) P##_U32(format) P##_U32(tlut_addr) \
  P##_U32(tlut_format) P##_U32(mode0) P##_U32(mode1) P##_U32(mip_levels) P##_FLAG(used)
#define COPY_FIELDS(P) P##_U32(dest_addr) P##_U32(dest_stride) P##_U32(src_x) P##_U32(src_y) P##_U32(src_w) \
  P##_U32(src_h) P##_U32(format) P##_FLAG(to_xfb) P##_FLAG(clear) P##_FLAG(intensity) P##_FLAG(half_scale) \
  P##_FLAG(is_depth) P##_FLAG(efb_alpha) P##_U32(clear_color) P##_U32(clear_z) P##_F32(y_scale)
#define HUD_FIELDS(P) P##_I32(damage) P##_I32(stocks) P##_F32(tag_x) P##_F32(tag_y) P##_FLAG(present) \
  P##_FLAG(tag_visible) P##_I32(combo_link) P##_F32(percent) P##_FLAG(stunned) P##_I32(nana_damage) P##_I32(team)

void write_texture(Writer& w, const TextureRef& rec, const std::unordered_map<const TextureSnapshot*, uint32_t>& textures) {
  TEX_FIELDS(FR_W)
  uint32_t index = kNoTexture;
  if (rec.used && rec.data) {
    auto found = textures.find(rec.data.get());
    if (found == textures.end()) throw std::runtime_error("frame record missed a texture");
    index = found->second;
  }
  w.u32(index);
}
void read_texture(Reader& r, TextureRef& rec, const std::vector<std::shared_ptr<const TextureSnapshot>>& textures) {
  TEX_FIELDS(FR_R)
  const uint32_t index = r.u32();
  if (index == kNoTexture) return;
  if (index >= textures.size()) throw std::runtime_error("frame record texture index is out of range");
  rec.data = textures[index];
}
void write_draw(Writer& w, const DrawCall& rec, const std::unordered_map<const TextureSnapshot*, uint32_t>& textures,
                bool tinted) {
  DRAW_PRE(FR_W) DRAW_VIEW(FR_W) DRAW_POST(FR_W) DRAW_STATE(FR_W)
  if (tinted) w.u32(rec.fighter_tint);
  for (const TextureRef& tex : rec.textures) write_texture(w, tex, textures);
}
DrawCall read_draw(Reader& r, const std::vector<std::shared_ptr<const TextureSnapshot>>& textures, bool tinted) {
  DrawCall rec;
  DRAW_PRE(FR_R) DRAW_VIEW(FR_R) DRAW_POST(FR_R) DRAW_STATE(FR_R)
  if (tinted) rec.fighter_tint = r.u32();
  for (TextureRef& tex : rec.textures) read_texture(r, tex, textures);
  return rec;
}
void write_copy(Writer& w, const EfbCopy& rec) { COPY_FIELDS(FR_W) }
EfbCopy read_copy(Reader& r) { EfbCopy rec{}; COPY_FIELDS(FR_R) return rec; }
void write_hud(Writer& w, const HudPlayerSnapshot& rec) { HUD_FIELDS(FR_W) }
void read_hud(Reader& r, HudPlayerSnapshot& rec) { HUD_FIELDS(FR_R) }

void check_count(size_t n, size_t limit, const char* what) {
  if (n > limit) throw std::runtime_error(std::string("frame record ") + what + " count is not believable");
}

bool bytes_equal(const void* a, const void* b, size_t n) { return std::memcmp(a, b, n) == 0; }

bool draw_header_equal(const DrawCall& left, const DrawCall& right) {
  return left.fighter_tint == right.fighter_tint DRAW_PRE(FR_C) DRAW_POST(FR_C);
}
bool draw_state_equal(const DrawCall& left, const DrawCall& right) { return true DRAW_STATE(FR_C); }
bool copy_equal(const EfbCopy& left, const EfbCopy& right) { return true COPY_FIELDS(FR_C); }
bool hud_equal(const HudPlayerSnapshot& left, const HudPlayerSnapshot& right) { return true HUD_FIELDS(FR_C); }

bool texture_equal(const TextureRef& left, const TextureRef& right, std::string* why) {
  if (!(true TEX_FIELDS(FR_C))) {
    *why = "texture descriptor";
    return false;
  }
  const bool adata = left.used && left.data, bdata = right.used && right.data;
  if (adata != bdata) { *why = "texture bytes present"; return false; }
  if (!adata) return true;
  if (left.data->hash != right.data->hash || left.data->image != right.data->image || left.data->palette != right.data->palette) {
    *why = "texture bytes";
    return false;
  }
  return true;
}

void arm_env() {
  static bool done = false;
  if (done) return;
  done = true;
  if (const char* dir = host::test_env::getenv("MELEE_RECORD_SCENES"); dir && *dir) scene_directory() = dir;
  const char* env = host::test_env::getenv("MELEE_RECORD_FRAMES");
  if (!env || !*env) return;
  std::string list = env;
  size_t at = 0;
  while (at < list.size()) {
    size_t end = list.find(';', at);
    if (end == std::string::npos) end = list.size();
    const std::string spec = list.substr(at, end - at);
    at = end + 1;
    if (spec.empty()) continue;
    std::string error;
    if (!add_spec(spec.c_str(), &error)) host::log("record-frame: %s", error.c_str());
  }
}

}  // namespace

bool parse_spec(const char* spec, std::string* path, std::string* error) {
  Request req;
  if (!parse_request(spec, &req, error)) return false;
  *path = req.path;
  return true;
}

bool add_spec(const char* spec, std::string* error) {
  Request req;
  if (!parse_request(spec, &req, error)) return false;
  requests().push_back(std::move(req));
  return true;
}

void observe(const Frame& frame) {
  arm_env();
  auto& list = requests();
  if (list.empty() && scene_directory().empty()) return;
  static uint32_t presented = 0;
  ++presented;
  if (!scene_directory().empty()) {
    static uint16_t last_scene = 0xFFFF;
    const uint16_t scene = uint16_t(frame.scene_major << 8 | frame.scene_minor);
    if (scene != last_scene) {
      last_scene = scene;
      char name[32];
      std::snprintf(name, sizeof name, "%02X_%02X.mfr1", frame.scene_major, frame.scene_minor);
      const std::string path = (std::filesystem::u8path(scene_directory()) / name).u8string();
      std::string error;
      if (!save(frame, path, &error)) host::log("record-frame: %s", error.c_str());
      else host::log("record-frame: wrote %s (presented %u, scene %u:%u, %zu draws)",
                     path.c_str(), presented, frame.scene_major, frame.scene_minor, frame.draws.size());
    }
  }
  bool pending = false;
  for (Request& req : list) {
    if (req.done) continue;
    bool hit = false;
    if (!req.scene) hit = presented == req.presented;
    else if (frame.scene_major == req.major && frame.scene_minor == req.minor) {
      if (!req.entered) { req.entered = true; req.entered_at = presented; }
      hit = presented == req.entered_at + req.skip;
    }
    if (!hit) { pending = true; continue; }
    req.done = true;
    std::string error;
    if (!save(frame, req.path, &error)) host::log("record-frame: %s", error.c_str());
    else host::log("record-frame: wrote %s (presented %u, scene %u:%u, %zu draws, %zu vertices)",
                   req.path.c_str(), presented, frame.scene_major, frame.scene_minor, frame.draws.size(), frame.vertices.size());
  }
  if (!pending) list.clear();
}

bool save(const Frame& frame, const std::string& path, std::string* error) {
  try {
    check_count(frame.vertices.size(), kMaxVertices, "vertex");
    check_count(frame.draws.size(), kMaxDraws, "draw");
    std::unordered_map<const TextureSnapshot*, uint32_t> index;
    std::vector<const TextureSnapshot*> textures;
    for (const DrawCall& d : frame.draws) {
      for (const TextureRef& t : d.textures) {
        if (!t.used || !t.data || index.count(t.data.get())) continue;
        check_count(textures.size() + 1, kMaxTextures, "texture");
        check_count(t.data->image.size() + t.data->palette.size(), kMaxTextureBytes, "texture byte");
        index.emplace(t.data.get(), uint32_t(textures.size()));
        textures.push_back(t.data.get());
      }
    }
    Writer w;
    w.bytes("MUF1", 4);
    const bool wide = frame.widescreen_aspect > 0.0f;
    const bool tinted = std::any_of(frame.draws.begin(), frame.draws.end(),
                                    [](const DrawCall& draw) { return draw.fighter_tint != 0; });
    w.u32(tinted ? kTintVersion : wide ? kWidescreenVersion : kRetailVersion);
    w.u32(uint32_t(frame.vertices.size()));
    w.u32(uint32_t(frame.segments.size()));
    w.u32(uint32_t(frame.draws.size()));
    w.u32(uint32_t(frame.copies.size()));
    w.u32(uint32_t(frame.commands.size()));
    w.u32(uint32_t(textures.size()));
    w.u64(frame.sequence);
    w.u32(frame.source_retrace); w.u32(frame.source_match_frame);
    w.u8(frame.scene_major); w.u8(frame.scene_minor); w.u8(uint8_t(frame.test_fill));
    const bool names = frame.player_names != nullptr;
    w.u8(names ? 4 : 0);
    if (wide || tinted) w.f32(frame.widescreen_aspect);
    if (!frame.vertices.empty()) w.bytes(frame.vertices.data(), frame.vertices.size() * sizeof(Vertex));
    for (const DrawSegment& s : frame.segments) { w.u32(s.first_vertex); w.u32(s.vertex_count); w.u32(s.primitive); }
    for (const TextureSnapshot* t : textures) {
      w.u32(uint32_t(t->image.size())); w.u32(uint32_t(t->palette.size())); w.u64(t->hash);
      if (!t->image.empty()) w.bytes(t->image.data(), t->image.size());
      if (!t->palette.empty()) w.bytes(t->palette.data(), t->palette.size());
    }
    for (const DrawCall& d : frame.draws) write_draw(w, d, index, tinted);
    for (const EfbCopy& c : frame.copies) write_copy(w, c);
    for (const FrameCommand& c : frame.commands) { w.u32(c.kind); w.u32(c.index); }
    for (const HudPlayerSnapshot& player : frame.hud_players) write_hud(w, player);
    if (names) for (const std::string& name : *frame.player_names) {
      w.u32(uint32_t(name.size())); w.bytes(name.data(), name.size());
    }
    const auto parent = std::filesystem::u8path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent);
    std::ofstream out(std::filesystem::u8path(path), std::ios::binary);
    if (!out) { *error = "record-frame: cannot write " + path; return false; }
    out.write(reinterpret_cast<const char*>(w.data().data()), std::streamsize(w.data().size()));
    if (!out) { *error = "record-frame: write failed " + path; return false; }
    return true;
  } catch (const std::exception& e) {
    *error = std::string("record-frame: ") + e.what();
    return false;
  }
}

bool load(const std::string& path, Frame& frame, std::string* error) {
  try {
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    if (!in) { *error = "frame record: cannot read " + path; return false; }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Reader r(bytes.data(), bytes.size());
    char magic[4];
    r.bytes(magic, 4);
    if (std::memcmp(magic, "MUF1", 4) != 0) throw std::runtime_error("not a frame record");
    const uint32_t version = r.u32();
    if (version != kRetailVersion && version != kWidescreenVersion && version != kTintVersion)
      throw std::runtime_error("unsupported frame record version");
    const uint32_t vertex_count = r.u32(), segment_count = r.u32(), draw_count = r.u32();
    const uint32_t copy_count = r.u32(), command_count = r.u32(), texture_count = r.u32();
    check_count(vertex_count, kMaxVertices, "vertex");
    check_count(draw_count, kMaxDraws, "draw");
    check_count(segment_count, kMaxDraws * 4, "segment");
    check_count(copy_count, 100000, "copy");
    check_count(command_count, kMaxDraws * 2, "command");
    check_count(texture_count, kMaxTextures, "texture");
    Frame loaded;
    loaded.sequence = r.u64();
    loaded.source_retrace = r.u32(); loaded.source_match_frame = r.u32();
    loaded.scene_major = r.u8(); loaded.scene_minor = r.u8(); loaded.test_fill = int8_t(r.u8());
    const uint8_t name_count = r.u8();
    if (version != kRetailVersion) {
      loaded.widescreen_aspect = r.f32();
      if (!(loaded.widescreen_aspect >= kStandardAspect && loaded.widescreen_aspect <= kMaxWideAspect) &&
          !(version == kTintVersion && loaded.widescreen_aspect == 0.0f))
        throw std::runtime_error("frame record has an invalid widescreen aspect");
    }
    loaded.vertices.resize(vertex_count);
    if (vertex_count) r.bytes(loaded.vertices.data(), size_t(vertex_count) * sizeof(Vertex));
    loaded.segments.resize(segment_count);
    for (DrawSegment& s : loaded.segments) { s.first_vertex = r.u32(); s.vertex_count = r.u32(); s.primitive = r.u32(); }
    std::vector<std::shared_ptr<const TextureSnapshot>> textures(texture_count);
    size_t texture_bytes = 0;
    for (uint32_t i = 0; i < texture_count; ++i) {
      auto snap = std::make_shared<TextureSnapshot>();
      const uint32_t image = r.u32(), palette = r.u32();
      snap->hash = r.u64();
      texture_bytes += size_t(image) + palette;
      check_count(texture_bytes, kMaxTextureBytes, "texture byte");
      snap->image.resize(image); snap->palette.resize(palette);
      if (image) r.bytes(snap->image.data(), image);
      if (palette) r.bytes(snap->palette.data(), palette);
      textures[i] = std::move(snap);
    }
    loaded.draws.reserve(draw_count);
    for (uint32_t i = 0; i < draw_count; ++i) loaded.draws.push_back(read_draw(r, textures, version == kTintVersion));
    loaded.copies.reserve(copy_count);
    for (uint32_t i = 0; i < copy_count; ++i) loaded.copies.push_back(read_copy(r));
    loaded.commands.reserve(command_count);
    for (uint32_t i = 0; i < command_count; ++i) {
      FrameCommand c; c.kind = FrameCommand::Kind(r.u32()); c.index = r.u32();
      loaded.commands.push_back(c);
    }
    for (HudPlayerSnapshot& player : loaded.hud_players) read_hud(r, player);
    if (name_count) {
      auto names = std::make_shared<std::array<std::string, 4>>();
      for (uint8_t i = 0; i < name_count && i < 4; ++i) (*names)[i] = r.str();
      loaded.player_names = std::move(names);
    }
    if (r.left() != 0) throw std::runtime_error("frame record has trailing bytes");
    frame = std::move(loaded);
    return true;
  } catch (const std::exception& e) {
    *error = std::string("frame record: ") + e.what();
    return false;
  }
}

bool same_draw_input(const Frame& a, const Frame& b, std::string* why) {
  auto fail = [&](const std::string& message) { *why = message; return false; };
  if (a.sequence != b.sequence || a.scene_major != b.scene_major || a.scene_minor != b.scene_minor ||
      a.test_fill != b.test_fill || a.source_retrace != b.source_retrace || a.source_match_frame != b.source_match_frame ||
      a.widescreen_aspect != b.widescreen_aspect)
    return fail("frame header");
  if (a.vertices.size() != b.vertices.size() ||
      (a.vertices.size() && !bytes_equal(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(Vertex))))
    return fail("vertices");
  if (a.segments.size() != b.segments.size()) return fail("segments");
  for (size_t i = 0; i < a.segments.size(); ++i)
    if (a.segments[i].first_vertex != b.segments[i].first_vertex || a.segments[i].vertex_count != b.segments[i].vertex_count ||
        a.segments[i].primitive != b.segments[i].primitive)
      return fail("segment " + std::to_string(i));
  if (a.draws.size() != b.draws.size()) return fail("draw count");
  for (size_t i = 0; i < a.draws.size(); ++i) {
    if (!draw_header_equal(a.draws[i], b.draws[i])) return fail("draw " + std::to_string(i) + " header");
    if (!draw_state_equal(a.draws[i], b.draws[i])) return fail("draw " + std::to_string(i) + " state");
    for (int t = 0; t < 8; ++t) {
      std::string texture_why;
      if (!texture_equal(a.draws[i].textures[t], b.draws[i].textures[t], &texture_why))
        return fail("draw " + std::to_string(i) + " " + texture_why);
    }
  }
  if (a.copies.size() != b.copies.size() || a.commands.size() != b.commands.size()) return fail("copies");
  for (size_t i = 0; i < a.copies.size(); ++i)
    if (!copy_equal(a.copies[i], b.copies[i])) return fail("copy " + std::to_string(i));
  for (size_t i = 0; i < a.commands.size(); ++i)
    if (a.commands[i].kind != b.commands[i].kind || a.commands[i].index != b.commands[i].index)
      return fail("command " + std::to_string(i));
  for (size_t i = 0; i < a.hud_players.size(); ++i)
    if (!hud_equal(a.hud_players[i], b.hud_players[i])) return fail("hud");
  const bool an = a.player_names != nullptr, bn = b.player_names != nullptr;
  if (an != bn) return fail("names");
  if (an && *a.player_names != *b.player_names) return fail("names");
  return true;
}

void fill_synthetic(Frame& frame) {
  frame = Frame{};
  frame.sequence = 1;
  frame.scene_major = 1;
  frame.scene_minor = 0;
  frame.test_fill = -1;
  auto data = std::make_shared<TextureSnapshot>();
  data->image.resize(64);
  for (int i = 0; i < 16; ++i) { data->image[i * 2] = 255; data->image[i * 2 + 1] = 255; data->image[32 + i * 2] = 0; data->image[33 + i * 2] = 0; }
  data->hash = 0x53594E5448455431ull;
  TextureRef texture;
  texture.addr = 0x1000; texture.width = texture.height = 4; texture.format = 6; texture.used = true; texture.data = data;
  DrawCall d{};
  d.primitive = 0x80; d.vertex_count = 4; d.components = VB_HAS_UV0; d.textures[0] = texture;
  d.posMatrices[0] = d.posMatrices[5] = d.posMatrices[10] = 1;
  d.matrix_index_a = 60u << 6;
  d.xf_regs[0x26] = 1; d.xf_regs[0x3F] = 1; d.xf_regs[0x40] = 5u << 7;
  auto f32 = [](float v) { uint32_t u; std::memcpy(&u, &v, 4); return u; };
  d.xf_regs[0x1A] = f32(320); d.xf_regs[0x1B] = f32(-240);
  d.xf_regs[0x1C] = f32(16777215); d.xf_regs[0x1D] = f32(662); d.xf_regs[0x1E] = f32(582); d.xf_regs[0x1F] = f32(16777215);
  d.xf_regs[0x20] = f32(1); d.xf_regs[0x22] = f32(1); d.xf_regs[0x24] = f32(1);
  d.bp.reg[BP_GENMODE] = 1;
  d.bp.reg[BP_BLENDMODE] = 24;
  d.bp.reg[BP_SCISSORTL] = (342u << 12) | 342u;
  d.bp.reg[BP_SCISSORBR] = ((342u + 639) << 12) | (342u + 479);
  d.bp.reg[BP_SCISSOROFFSET] = (171u << 10) | 171u;
  d.bp.reg[BP_TREF] = 64;
  d.bp.reg[BP_TEV_KSEL] = 4; d.bp.reg[BP_TEV_KSEL + 1] = 14;
  d.bp.reg[BP_TEV_COLOR_ENV] = 0x8fff8;
  d.bp.reg[BP_TEV_ALPHA_ENV] = 0x8ffc0;
  d.bp.reg[BP_ALPHACOMPARE] = (7u << 16) | (7u << 19);
  const float xy[4][2] = {{-1.f, -1.f}, {0.f, -1.f}, {0.f, 1.f}, {-1.f, 1.f}};
  for (auto& p : xy) {
    Vertex v{};
    v.pos[0] = p[0]; v.pos[1] = p[1]; v.uv[0][0] = v.uv[0][1] = 0.5f;
    frame.vertices.push_back(v);
  }
  EfbCopy clear{};
  clear.src_w = 640; clear.src_h = 480; clear.clear = true; clear.clear_color = 0xff000000; clear.clear_z = 0xffffff; clear.dest_addr = 0x3000;
  frame.copies.push_back(clear);
  frame.commands.push_back({FrameCommand::Copy, 0});
  frame.draws.push_back(d);
  frame.commands.push_back({FrameCommand::Draw, 0});
  EfbCopy present{};
  present.to_xfb = true; present.src_w = 640; present.src_h = 480; present.y_scale = 1;
  frame.copies.push_back(present);
  frame.commands.push_back({FrameCommand::Copy, 1});
}

}  // namespace gx::frame_record
