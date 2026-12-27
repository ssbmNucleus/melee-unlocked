// The structure check of costume, stage, and menu archives (model_check.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "model_check.h"
#include "texture_pixels.h"
#include "../gx/gx_texture.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <mutex>
#include <new>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace host::model_check {
namespace {

struct Refusal { std::string why; };
[[noreturn]] void refuse(std::string why) { throw Refusal{std::move(why)}; }

std::string hex(uint32_t value) {
  static const char digits[] = "0123456789abcdef";
  std::string text = "0x";
  bool started = false;
  for (int shift = 28; shift >= 0; shift -= 4) {
    const uint32_t digit = (value >> shift) & 15;
    if (digit || started || shift == 0) { text += digits[digit]; started = true; }
  }
  return text;
}

bool ends_with(const std::string& s, const char* tail) {
  const size_t n = std::strlen(tail);
  return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

// Bytes of one GX texture level: whole tiles of the format's tile size. 0: not a format the game loads.
uint64_t gx_level_bytes(uint32_t format, uint32_t width, uint32_t height) {
  uint32_t bits, tw, th;
  switch (format) {
    case 0: case 8: case 14: bits = 4; tw = 8; th = 8; break;            // I4, C4, CMPR
    case 1: case 2: case 9: bits = 8; tw = 8; th = 4; break;             // I8, IA4, C8
    case 3: case 4: case 5: case 10: bits = 16; tw = 4; th = 4; break;   // IA8, RGB565, RGB5A3, C14X2
    case 6: bits = 32; tw = 4; th = 4; break;                            // RGBA8
    default: return 0;
  }
  const uint64_t w = (uint64_t(width) + tw - 1) / tw * tw, h = (uint64_t(height) + th - 1) / th * th;
  return w * h * bits / 8;
}


// What owns an animation track: the track types each may carry differ.
enum class Owner { Joint, Material, Texture, Shape, Light };

// One vertex attribute of a mesh, as the game hands it to GX (pobj.c setupVtxDesc, setupArrayDesc).
struct Attribute {
  bool present = false;
  uint32_t type = 0;       // 1 direct, 2 an 8-bit index, 3 a 16-bit index
  uint32_t count = 0, format = 0, stride = 0;
  uint32_t array = 0;      // data offset of the array an index reads
  uint32_t element = 0;    // bytes the renderer reads at array + index * stride
  uint32_t direct = 0;     // bytes in the display list when the attribute is direct
};
// GX's order of attributes in a vertex: the position matrix index, the eight texture matrix indices,
// position, normal, two colors, eight texture coordinates.
struct VertexFormat {
  Attribute slot[21];
  uint32_t order[21] = {};   // the descriptor list's own order (the shape set's reader goes by it)
  uint32_t listed = 0;
  bool has_position = false;
};
enum { kSlotPosMtx = 0, kSlotTexMtx0 = 1, kSlotPos = 9, kSlotNrm = 10, kSlotClr0 = 11, kSlotTex0 = 13 };

struct LargeImage {
  uint32_t width, height, format, bytes;
  std::vector<uint32_t> descriptors;
};
using LargeImages = std::map<uint32_t, LargeImage>;  // shared pixels, by data offset

class Walker {
 public:
  Walker(Kind kind, const uint8_t* file, size_t size, Verdict* out, bool census)
      : kind_(kind), file_(file), size_(size), out_(out), census_(census) {}

  void run(LargeImages* large = nullptr) {
    large_ = large;
    container();
    switch (kind_) {
      case Kind::Costume: costume(); break;
      case Kind::Stage: stage(); break;
      case Kind::MainMenu: main_menu(); break;
      case Kind::CharacterSelect: select_menu("MnSelectChrDataTable", 0x10); break;
      case Kind::StageSelect: select_menu("MnSelectStageDataTable", 0xb0); break;
    }
    deferred();
    if (large_) {
      // GX reads whole 32-byte tiles. Never rewrite a pointer, including another
      // image descriptor, or count overlapping pixel ranges against the budget twice.
      uint32_t end = 0;
      for (const auto& [offset, image] : *large_) {
        if (offset < end) refuse("overlapping textures");
        end = offset + image.bytes;
        if (std::find(mark_.begin() + offset / 4, mark_.begin() + end / 4, 1) != mark_.begin() + end / 4)
          refuse("a texture contains a relocated pointer");
      }
    }
    note("work", work_);
  }

  void effect(uint32_t joint, uint32_t anim, uint32_t material_anim, std::vector<DrawRange>* ranges, bool typed) {
    draw_ = ranges;
    typed_draw_ = typed;
    container();
    joint_tree(joint, "effect model");
    if (anim != UINT32_MAX) animjoint_tree(anim, "effect model");
    if (material_anim != UINT32_MAX) matanim_tree(material_anim, "effect model");
    deferred();
  }

 private:
  const Kind kind_;
  const uint8_t* const file_;
  const size_t size_;
  Verdict* const out_;
  const bool census_;
  LargeImages* large_ = nullptr;
  std::vector<DrawRange>* draw_ = nullptr;
  bool typed_draw_ = false;

  void draw(uint32_t at, uint64_t size, DrawRange::Kind kind, uint8_t mask = 0xFF,
            DrawRange::Value value = DrawRange::Untyped, uint8_t texture = 0) const {
    if (draw_ && at <= n_ && size <= n_ - at) draw_->push_back({at, uint32_t(size), mask, kind, UINT32_MAX, value, 0, 0, texture});
  }

  const uint8_t* d_ = nullptr;   // the data block
  uint32_t n_ = 0;               // its length
  uint64_t raw_ = 0;             // bytes from the data block's start to the file's end
  std::vector<uint8_t> mark_;    // per word of the data block: 1 listed by the relocation table, 2 filled from another file
  std::vector<std::pair<std::string, uint32_t>> roots_;
  uint64_t work_ = 0;
  std::unordered_set<uint64_t> done_;
  std::unordered_map<uint32_t, uint32_t> joint_tree_;   // joint -> the tree it belongs to
  std::unordered_set<uint32_t> sizeless_images_;        // image descriptors of 0 by 0 (image())
  std::unordered_set<uint32_t> sizeless_materials_;     // materials with a texture of such an image
  std::vector<uint32_t> tree_root_;
  std::unordered_map<uint32_t, VertexFormat> formats_;
  std::vector<uint32_t> animated_joints_;   // joints an animation names (aobj.c obj_id), checked last

  enum Type : uint64_t { kMaterial = 1, kTexture, kImage, kPalette, kMesh, kMatAnimJoint, kMatAnim, kTexAnim,
                         kAnimation, kAnimJoint, kShapeAnimJoint, kSpline, kLight, kCamera };
  bool fresh(Type type, uint32_t at, uint32_t tree = 0) {
    return done_.insert(uint64_t(type) << 56 | uint64_t(tree) << 32 | at).second;
  }

  // ---- census (the corpus tool): the largest value met per key ----
  void note(const char* key, uint64_t value = 1) {
    if (!census_) return;
    uint64_t& slot = out_->census[key];
    slot = std::max(slot, value);
  }
  void note_value(const char* key, uint64_t value) {
    if (!census_) return;
    ++out_->census[std::string(key) + "=" + std::to_string(value)];
  }

  void work(uint64_t count = 1) {
    work_ += count;
    if (work_ > Limits::kWork) refuse("it holds more model data than the check reads (" + std::to_string(Limits::kWork) + " items)");
  }

  // ---- the one bounded reader of the data block ----
  void need(uint64_t at, uint64_t count, const char* what) const {
    if (at > n_ || count > n_ - at) refuse(std::string(what) + " runs past the file");
  }
  // Bulk bytes a descriptor leads to (pixels, a palette, a vertex array): they start in the data block
  // and may run on into the tables after it, never past the file itself.
  void need_bytes(uint64_t at, uint64_t count, const char* what) const {
    const uint64_t end = menu() ? n_ : raw_;
    if (at > n_ || count > end - at) refuse(std::string(what) + " runs past the file");
  }
  uint8_t u8(uint64_t at, const char* what) const { need(at, 1, what); return d_[at]; }
  uint16_t u16(uint64_t at, const char* what) const { need(at, 2, what); return uint16_t(d_[at] << 8 | d_[at + 1]); }
  uint32_t u32(uint64_t at, const char* what) const {
    need(at, 4, what);
    return uint32_t(d_[at]) << 24 | uint32_t(d_[at + 1]) << 16 | uint32_t(d_[at + 2]) << 8 | d_[at + 3];
  }
  float f32(uint64_t at, const char* what) const {
    const uint32_t bits = u32(at, what);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
  }
  float finite(uint64_t at, const char* what) const {
    const float value = f32(at, what);
    if (!std::isfinite(value)) refuse(std::string(what) + " holds a value that is not a number");
    return value;
  }
  // A number the game computes with and never sizes or indexes anything by: only that it is in the file.
  void real(uint64_t at, const char* what) const { u32(at, what); }
  void aligned(uint32_t at, const char* what) const {
    if (at & 3) refuse(std::string(what) + " is not on a 4-byte boundary");
  }

  // A pointer field. True: the relocation table lists it and *target is where it leads (inside the
  // data block). False: the field is empty. A stage file's slot that names a symbol of another file is
  // empty too: the game clears every such slot when it loads the file (lb/lbarchive.c
  // lbArchive_InitializeDAT) and never fills one. Anything else is refused: the game would follow it
  // outside the file.
  bool addr(uint32_t field, uint32_t* target, const char* what) const {
    const uint32_t value = u32(field, what);
    const uint8_t mark = (field & 3) ? 0 : mark_[field >> 2];
    if (mark == 1) {
      if (value >= n_) refuse(std::string(what) + " leads past the file");
      *target = value;
      return true;
    }
    if (mark == 2) return false;
    if (value != 0)
      refuse(std::string(what) + " holds a value the relocation table does not list as an address");
    return false;
  }
  // A class name: the game tests the field for empty and never follows it (class.c
  // hsdSearchClassInfo has no table to search; model tools keep a mesh's name there). Only that the
  // field itself is in the file.
  void class_name(uint32_t field, const char* what) const { u32(field, what); }
  void none(uint32_t field, const char* what) const {
    uint32_t unused;
    if (addr(field, &unused, what)) refuse(std::string(what) + " is set; the game's own files leave it empty");
  }

  // ---- the container (archive.c HSD_ArchiveParse, HSD_ArchiveCheck, Locate, HSD_ArchiveLocateExtern) ----
  uint32_t file32(uint64_t at) const {
    return uint32_t(file_[at]) << 24 | uint32_t(file_[at + 1]) << 16 | uint32_t(file_[at + 2]) << 8 | file_[at + 3];
  }
  void container() {
    const bool costume = kind_ == Kind::Costume;
    if (size_ < 0x20) refuse("its header is cut short");
    if (size_ > (costume ? Limits::kCostumeBytes : Limits::kStageBytes)) refuse("it is larger than the game loads");
    if (file32(0) != size_) refuse("its header size is not the file's length");
    const uint64_t data = file32(4), relocations = file32(8), publics = file32(12), externs = file32(16);
    if (relocations > size_ / 4 || !publics || publics > Limits::kRoots || externs > Limits::kExterns)
      refuse("its table counts are out of range");
    // A costume handed to one port is parsed without the step that clears such slots (mu_port_costume.c).
    if (costume && externs) refuse("it names data in another file; a costume stands alone");
    const uint64_t table = 0x20 + data + relocations * 4, strings = table + (publics + externs) * 8;
    if (data > size_ || table > size_ || strings > size_) refuse("its tables run past the file");
    d_ = file_ + 0x20;
    n_ = uint32_t(data);
    raw_ = size_ - 0x20;
    mark_.assign(size_t(n_ / 4) + 1, 0);
    for (uint64_t i = 0; i < relocations; ++i) {
      const uint32_t field = file32(0x20 + data + i * 4);
      if ((field & 3) || uint64_t(field) + 4 > n_) refuse("a relocation entry is unaligned or outside the data block");
      if (mark_[field >> 2]) refuse("a word is relocated twice");
      mark_[field >> 2] = 1;
      if (u32(field, "a relocated word") > n_) refuse("a relocated word leads outside the data block");
    }
    // The last NUL of the string table: every symbol must end at or before it.
    uint64_t end = size_;
    while (end > strings && file_[end - 1] != 0) --end;
    std::unordered_set<std::string> names;
    for (uint64_t i = 0; i < publics + externs; ++i) {
      const uint32_t at = file32(table + i * 8);
      const uint64_t name = strings + file32(table + i * 8 + 4);
      if (name >= end) refuse("a symbol lies outside the string table");
      size_t length = 0;
      while (file_[name + length]) {   // ends inside the table: the table's last byte before `end` is NUL
        const uint8_t c = file_[name + length];
        if (c < 0x20 || c > 0x7e || ++length > 255) refuse("a symbol is not a short printable name");
      }
      if (!length) refuse("a symbol is empty");
      std::string symbol(reinterpret_cast<const char*>(file_ + name), length);
      if (i < publics) {
        if (at >= n_) refuse("a root lies outside the data block");
        if (!names.insert(symbol).second) refuse("root " + symbol + " is named twice");
        roots_.emplace_back(std::move(symbol), at);
        continue;
      }
      // A chain of slots through the data block, ended by 0xFFFFFFFF; each gets the symbol's address.
      uint32_t slot = at;
      for (uint32_t steps = 0; slot != 0xFFFFFFFFu; ++steps) {
        if ((slot & 3) || uint64_t(slot) + 4 > n_) refuse("a slot filled from another file lies outside the data block");
        if (mark_[slot >> 2]) refuse("a slot filled from another file is listed twice");
        if (steps > n_ / 4) refuse("the slots filled from another file loop");
        mark_[slot >> 2] = 2;
        ++out_->facts.externs;
        work();
        slot = u32(slot, "a slot filled from another file");
      }
    }
  }
  bool root(const char* name, uint32_t* at) const {
    for (const auto& r : roots_)
      if (r.first == name) { *at = r.second; return true; }
    return false;
  }
  bool menu() const { return kind_ != Kind::Costume && kind_ != Kind::Stage; }

  // ---- joint trees (jobj.c JObjLoad) ----
  static constexpr uint32_t kJointFlags =
      0x1u | 0x2u | 0x4u | 0x8u | 0x10u | 0x20u | 0x40u | 0x80u | 0x100u | 0xE00u | 0x2000u | 0x4000u | 0x8000u | 0x10000u |
      0x20000u | 0x40000u | 0x80000u | 0x100000u | 0x600000u | 0x800000u | 0x1000000u | 0x2000000u | 0x0C000000u | 0x70000000u;
  void joint_tree(uint32_t root, const std::string& name) {
    const auto known = joint_tree_.find(root);
    if (known != joint_tree_.end()) {
      if (tree_root_[known->second] == root) return;   // two names for one tree
      refuse(name + ": its root is a joint inside another tree");
    }
    const uint32_t tree = uint32_t(tree_root_.size());
    tree_root_.push_back(root);
    const uint32_t most = kind_ == Kind::Costume ? Limits::kCostumeJoints : Limits::kStageJoints;
    struct Item { uint32_t at, depth, links; };
    std::vector<Item> stack{{root, 0, 0}};
    std::vector<uint32_t> order;
    while (!stack.empty()) {
      const Item item = stack.back();
      stack.pop_back();
      work();
      const uint32_t j = item.at;
      aligned(j, "a joint");
      need(j, 0x40, "a joint");
      if (!joint_tree_.emplace(j, tree).second) refuse(name + ": a joint is reached twice (the tree loops or shares a joint)");
      if (order.size() >= most) refuse(name + ": more than " + std::to_string(most) + " joints");
      if (item.depth > Limits::kJointDepth) refuse(name + ": joints nest more than " + std::to_string(Limits::kJointDepth) + " deep");
      // The loader calls itself for a child and for a next joint alike (jobj.c JObjLoad).
      if (item.links > Limits::kJointLinks) refuse(name + ": a chain of joints is longer than " + std::to_string(Limits::kJointLinks));
      order.push_back(j);
      note("joint.depth", item.depth);
      note("joint.links", item.links);
      class_name(j, "a joint's class name");
      const uint32_t flags = u32(j + 4, "a joint");
      if (kind_ == Kind::Stage && !(flags & (0x20u | 0x4000u))) {
        draw(j + 4, 1, DrawRange::Color, 0x70, DrawRange::JointPass);
        // Effect joints never go through ftParts. Its metal-shading flags are renderer state here.
        draw(j + 5, 1, DrawRange::Color, 0x1C, DrawRange::JointPass);
      }
      // An instance joint's child is another tree's joint, looked up when the tree is loaded; the game
      // stops when it is not there (jobj.c HSD_JObjResolveRefs).
      if (flags & 0x1000u) refuse(name + ": it has an instance joint");
      if (flags & ~kJointFlags) refuse(name + ": a joint has a flag the game does not have (" + hex(flags & ~kJointFlags) + ")");
      uint32_t target;
      if (addr(j + 0x0C, &target, "a joint's next")) stack.push_back({target, item.depth, item.links + 1});
      if (addr(j + 0x08, &target, "a joint's child")) stack.push_back({target, item.depth + 1, item.links + 1});
      for (uint32_t k = 0x14; k < 0x38; k += 4) real(j + k, "a joint's rest pose");
      if (addr(j + 0x38, &target, "a joint's bind matrix")) {
        aligned(target, "a bind matrix");
        for (uint32_t k = 0; k < 48; k += 4) real(target + k, "a bind matrix");
      }
      none(j + 0x3C, "a joint's constraint");
    }
    out_->facts.joints += uint32_t(order.size());
    note("tree.joints", order.size());
    // The tree is whole: now what hangs on each joint (a mesh may name any joint of its tree).
    for (const uint32_t j : order) {
      const uint32_t flags = u32(j + 4, "a joint");
      uint32_t target;
      if (flags & 0x4000u) {
        if (kind_ == Kind::Costume) refuse(name + ": it has a spline joint");
        if (!addr(j + 0x10, &target, "a joint's spline")) refuse(name + ": a spline joint has no spline");
        spline(target);
      } else if (flags & 0x20u) {
        // The particle list's links are not relocated (jobj.c): none may be present.
        if (addr(j + 0x10, &target, "a particle joint's list")) refuse(name + ": it has a particle joint with a particle list");
      } else if (addr(j + 0x10, &target, "a joint's display object")) {
        display_objects(target, tree, name);
      }
    }
  }

  // A spline (spline.c): its control points, and the segment tables an arc-length lookup reads.
  void spline(uint32_t at) {
    if (!fresh(kSpline, at)) return;
    work();
    aligned(at, "a spline");
    need(at, 0x18, "a spline");
    const uint32_t type = u8(at, "a spline");
    const int32_t count = int16_t(u16(at + 2, "a spline"));
    note_value("spline.type", type);
    if (type > 3) refuse("a spline has an unknown type");
    if (count < 2 || count > 1024) refuse("a spline's point count is out of range");
    real(at + 4, "a spline");
    real(at + 0x0C, "a spline");
    uint32_t target;
    // Points: a Bezier curve keeps three a segment and one more; a B-spline and a cardinal curve read
    // one before and two after the segment's own.
    const uint64_t points = type == 1 ? uint64_t(count - 1) * 3 + 1 : type == 0 ? uint64_t(count) : uint64_t(count) + 2;
    if (!addr(at + 8, &target, "a spline's points")) refuse("a spline has no points");
    need(target, points * 12, "a spline's points");
    if (addr(at + 0x10, &target, "a spline's segment lengths")) need(target, uint64_t(count) * 4, "a spline's segment lengths");
    else if (type != 0) note("spline.nolengths");
    if (addr(at + 0x14, &target, "a spline's segment table")) need(target, uint64_t(count - 1) * 20, "a spline's segment table");
  }

  // ---- display objects, materials, textures (dobj.c, mobj.c, tobj.c) ----
  void display_objects(uint32_t first, uint32_t tree, const std::string& name) {
    const uint32_t most = kind_ == Kind::Costume ? Limits::kDisplayObjects : Limits::kStageDisplayObjects;
    uint32_t count = 0;
    for (uint32_t d = first;;) {
      work();
      if (++count > most) refuse(name + ": a joint has more than " + std::to_string(most) + " display objects");
      aligned(d, "a display object");
      need(d, 0x10, "a display object");
      class_name(d, "a display object's class name");
      uint32_t target;
      // The game sets a display object's material up before it draws its meshes, with no test for none (dobj.c).
      if (!addr(d + 8, &target, "a display object's material")) refuse(name + ": a display object has no material");
      const uint32_t its_material = target;
      material(its_material);
      bool draws = false;
      if (addr(d + 0x0C, &target, "a display object's mesh")) draws = meshes(target, tree, name);
      else note("dobj.nomesh");
      // An image of no size (see image()): only where nothing is drawn with it.
      if (draws && sizeless_materials_.count(its_material))
        refuse(name + ": a mesh that is drawn has a texture whose image has no size");
      ++out_->facts.display_objects;
      if (!addr(d + 4, &target, "a display object's next")) break;
      d = target;
    }
    note("joint.dobjs", count);
  }

  void material(uint32_t at) {
    if (!fresh(kMaterial, at)) return;
    work();
    aligned(at, "a material");
    need(at, 0x18, "a material");
    class_name(at, "a material's class name");
    const uint32_t mode = u32(at + 4, "a material");
    draw(at + 4, 4, DrawRange::Color, 0xFF, DrawRange::MaterialBlend);
    if ((mode & 0x60000000u) == 0x20000000u) refuse("a material has blending flags the game stops on");
    note_value("material.modebits", mode & ~0x7FFFu);
    uint32_t target;
    if (addr(at + 8, &target, "a material's texture") && textures(target)) sizeless_materials_.insert(at);
    if (!addr(at + 0x0C, &target, "a material's colors")) refuse("a material has no colors");
    aligned(target, "a material's colors");
    need(target, 0x14, "a material's colors");
    draw(target, 0x0C, DrawRange::Color, 0xFF, DrawRange::Rgba);
    real(target + 0x0C, "a material's alpha");
    real(target + 0x10, "a material's shininess");
    // +0x10, a render descriptor: the game never reads it (mobj.c MObjLoad).
    if (addr(at + 0x14, &target, "a material's pixel settings")) {
      need(target, 12, "a material's pixel settings");
      draw(target, 12, DrawRange::Color);
      // type, source and destination factor, logic operation, depth and alpha comparisons, alpha operation
      if (u8(target + 4, "pixel settings") > 3 || u8(target + 5, "pixel settings") > 7 || u8(target + 6, "pixel settings") > 7 ||
          u8(target + 7, "pixel settings") > 15 || u8(target + 8, "pixel settings") > 7 || u8(target + 9, "pixel settings") > 7 ||
          u8(target + 10, "pixel settings") > 3 || u8(target + 11, "pixel settings") > 7)
        refuse("a material's pixel settings hold a value GX does not have");
    }
    ++out_->facts.materials;
  }

  // True when one of the textures has an image of no size.
  bool textures(uint32_t first) {
    uint32_t count = 0;
    bool sizeless = false;
    for (uint32_t t = first;;) {
      work();
      if (++count > Limits::kTextures) refuse("a material has more than " + std::to_string(Limits::kTextures) + " textures");
      texture(t);
      uint32_t target;
      if (addr(t + 0x4C, &target, "a texture's image") && sizeless_images_.count(target)) sizeless = true;
      if (!addr(t + 4, &target, "a texture's next")) break;
      t = target;
    }
    note("material.textures", count);
    return sizeless;
  }

  void texture(uint32_t at) {
    aligned(at, "a texture");
    need(at, 0x5C, "a texture");
    if (!fresh(kTexture, at)) return;
    class_name(at, "a texture's class name");
    const uint32_t id = u32(at + 8, "a texture"), source = u32(at + 0x0C, "a texture");
    note_value("texture.id", id);
    note_value("texture.src", source);
    // The game numbers a material's textures again when it loads it (tobj.c HSD_TObjAssignResources);
    // the file's own number is one of GX's eight all the same in every file met.
    if (id > 7) refuse("a texture names a texture map GX does not have");
    if (source > 20) refuse("a texture names a coordinate source GX does not have");
    for (uint32_t k = 0x10; k < 0x34; k += 4) real(at + k, "a texture's placement");
    if (u32(at + 0x34, "a texture") > 2 || u32(at + 0x38, "a texture") > 2) refuse("a texture has an unknown wrap mode");
    if (!u8(at + 0x3C, "a texture") || !u8(at + 0x3D, "a texture")) refuse("a texture repeats zero times (the game stops on that)");
    const uint32_t flags = u32(at + 0x40, "a texture");
    note_value("texture.coord", flags & 0xF);
    note_value("texture.flagbits", flags & ~0x00FF01FFu);
    if ((flags & 0xF) > 6 || ((flags >> 16) & 0xF) > 8 || ((flags >> 20) & 0xF) > 7 || (flags & ~0x01FF01FFu))
      refuse("a texture has a blend setting the game does not have");
    real(at + 0x44, "a texture's blending");
    if (u32(at + 0x48, "a texture") > 5) refuse("a texture has an unknown magnification filter");
    uint32_t target, format = 0xFFFFFFFFu;
    if (!addr(at + 0x4C, &target, "a texture's image")) refuse("a texture has no image (the game stops on that)");
    format = image(target, true);
    // An image of no size is not loaded, and neither is its palette (the game leaves the texture before both).
    const bool sizeless = sizeless_images_.count(target) != 0;
    const bool indexed = (format == 8 || format == 9 || format == 10) && !sizeless;
    if (addr(at + 0x50, &target, "a texture's palette")) { if (!sizeless) palette(target); }
    else if (indexed) refuse("a texture has a color-index image and no palette (the game stops on that)");
    if (addr(at + 0x54, &target, "a texture's level-of-detail settings")) {
      need(target, 0x10, "a texture's level-of-detail settings");
      if (u32(target, "level-of-detail settings") > 5 || u32(target + 0x0C, "level-of-detail settings") > 2)
        refuse("a texture's level-of-detail settings hold a value GX does not have (filter " +
               std::to_string(u32(target, "level-of-detail settings")) + ", anisotropy " +
               std::to_string(u32(target + 0x0C, "level-of-detail settings")) + ")");
      real(target + 4, "level-of-detail settings");
    }
    if (addr(at + 0x58, &target, "a texture's color settings")) {
      need(target, 0x20, "a texture's color settings");
      draw(target + 0x10, 12, DrawRange::Color, 0xFF, DrawRange::TevRgba);
      // operations, biases, scales (clamps are flags); the inputs are read by a switch
      if (u8(target, "color settings") > 15 || u8(target + 1, "color settings") > 15 || u8(target + 2, "color settings") > 3 ||
          u8(target + 3, "color settings") > 3 || u8(target + 4, "color settings") > 3 || u8(target + 5, "color settings") > 3)
        refuse("a texture's color settings hold a value GX does not have");
    }
    ++out_->facts.textures;
  }

  // An image descriptor and its bytes: every level the renderer reads for the format and size.
  // `may_be_sizeless`: a material's own texture, where an image of 0 by 0 is admitted and remembered.
  // Model tools leave one on each mesh they empty when a model is replaced. The game does not load an
  // image of no size (tobj.c HSD_TObjSetup), so its data is not read and is not checked; the display
  // object whose material has it may draw nothing (display_objects). A texture animation's table may
  // hold one as well (the tools empty those tables the same way): it is not loaded either.
  uint32_t image(uint32_t at, bool may_be_sizeless = false) {
    aligned(at, "an image descriptor");
    need(at, 0x18, "an image descriptor");
    const uint32_t format = u32(at + 8, "an image descriptor");
    const uint32_t width = u16(at + 4, "an image descriptor"), height = u16(at + 6, "an image descriptor");
    if (!width && !height) {
      if (!may_be_sizeless) refuse("an image's size is out of range (0 by 0; GX draws up to 1024)");
      if (!gx_level_bytes(format, 8, 8)) refuse("an image has a format the game does not load");
      if (sizeless_images_.insert(at).second) note("image.sizeless");
      return format;
    }
    if (!fresh(kImage, at)) return format;
    work();
    const uint32_t mipmap = u32(at + 0x0C, "an image descriptor");
    const float low = finite(at + 0x10, "an image's level range"), high = finite(at + 0x14, "an image's level range");
    const bool large = width > Limits::kImageSide || height > Limits::kImageSide;
    // Only the conversion pass may read a larger source. No palettes or mip chains.
    if (!width || !height) refuse("an image's size is out of range (one side is zero)");
    if (large && (!large_ || mipmap || (format > 6 && format != 14)))
      refuse("an image's size is out of range (" + std::to_string(width) + " by " + std::to_string(height) + "; GX draws up to 1024)");
    if (!gx_level_bytes(format, 8, 8)) refuse("an image has a format the game does not load");
    if (mipmap > 1) refuse("an image's mipmap setting is neither on nor off");
    if (low < 0 || high < low || high > float(Limits::kMipLevels - 1)) refuse("an image's level range is out of range");
    uint32_t levels = mipmap ? uint32_t(std::ceil(high)) + 1 : 1;
    uint64_t bytes = 0;
    for (uint32_t level = 0, w = width, h = height; level < levels; ++level) {
      bytes += gx_level_bytes(format, w, h);
      if (w == 1 && h == 1) break;
      w = std::max(1u, w / 2); h = std::max(1u, h / 2);
    }
    uint32_t target;
    if (!addr(at, &target, "an image's data")) refuse("an image has no data (the game stops on that)");
    if (target > n_ || bytes > (menu() ? n_ : raw_) - target)
      refuse("an image's data runs past the file (" + std::to_string(width) + " by " + std::to_string(height) + ", format " +
             std::to_string(format) + ", " + std::to_string(levels) + " levels: " + std::to_string(bytes) + " bytes at " +
             std::to_string(target) + " of " + std::to_string(n_) + ")");
    if (large) {
      if (bytes > n_ - target || (target & 31) || mark_[at / 4 + 1] || mark_[at / 4 + 2])
        refuse("incomplete or invalid texture storage");
      auto& image = (*large_)[target];
      if (image.descriptors.empty()) image = {width, height, format, uint32_t(bytes), {}};
      else if (width != image.width || height != image.height || format != image.format)
        refuse("shared texture has conflicting dimensions or formats");
      image.descriptors.push_back(at);
    }
    note_value("image.format", format);
    draw(target, bytes, DrawRange::Texture, 0xFF, DrawRange::Untyped, uint8_t(format));
    note("image.levels", levels);
    ++out_->facts.images;
    out_->facts.image_bytes += bytes;
    return format;
  }

  // `may_be_empty`: a palette of an emptied texture animation table (texture_animations), where one
  // with no entries is admitted; nothing of it is loaded.
  void palette(uint32_t at, bool may_be_empty = false) {
    aligned(at, "a palette descriptor");
    need(at, 0x10, "a palette descriptor");
    const uint32_t format = u32(at + 4, "a palette descriptor"), entries = u16(at + 0x0C, "a palette descriptor");
    if (!entries && may_be_empty) { note("palette.empty"); return; }
    if (!fresh(kPalette, at)) return;
    work();
    if (format > 2) refuse("a palette has a format GX does not have");
    // An erased palette in menu art loads zero bytes into GX's texture memory.
    uint32_t target;
    if (menu() && !entries) {
      addr(at, &target, "a palette's data");
      return;
    }
    if (!entries || entries > Limits::kPaletteEntries) refuse("a palette's entry count is out of range");
    if (!addr(at, &target, "a palette's data")) refuse("a palette has no data");
    need_bytes(target, (uint64_t(entries) + 15) / 16 * 32, "a palette's data");   // loaded in runs of 16 entries
    draw(target, uint64_t(entries) * 2, DrawRange::Texture, 0xFF, DrawRange::Untyped, format == 2 ? 5 : 0);
    note("palette.entries", entries);
    ++out_->facts.palettes;
  }

  // ---- meshes (pobj.c) ----
  // True when one of the meshes has a display list to draw.
  bool meshes(uint32_t first, uint32_t tree, const std::string& name) {
    uint32_t count = 0;
    bool draws = false;
    for (uint32_t p = first;;) {
      work();
      if (++count > Limits::kMeshes) refuse(name + ": a display object has more than " + std::to_string(Limits::kMeshes) + " meshes");
      aligned(p, "a mesh");
      need(p, 0x18, "a mesh");
      if (u16(p + 0x0E, "a mesh")) draws = true;
      if (fresh(kMesh, p, tree + 1)) mesh(p, tree, name);
      uint32_t target;
      if (!addr(p + 4, &target, "a mesh's next")) break;
      p = target;
    }
    note("dobj.meshes", count);
    return draws;
  }

  bool joint_of(uint32_t at, uint32_t tree) const {
    const auto it = joint_tree_.find(at);
    return it != joint_tree_.end() && it->second == tree;
  }

  void mesh(uint32_t at, uint32_t tree, const std::string& name) {
    class_name(at, "a mesh's class name");
    uint32_t target;
    if (!addr(at + 8, &target, "a mesh's vertex descriptors")) refuse(name + ": a mesh has no vertex descriptors");
    const VertexFormat& format = vertex_format(target);
    const uint32_t flags = u16(at + 0x0C, "a mesh"), lists = u16(at + 0x0E, "a mesh");
    note_value("mesh.flags", flags);
    // The type (0x3000), the two cull bits, and the low four bits model tools set (the game reads none of those four).
    if (flags & ~0xF00Fu) refuse(name + ": a mesh has a flag the game does not have");
    const uint32_t type = flags & 0x3000u;
    uint32_t envelopes = 0, shape_vertices = 0, shape_normals = 0;
    bool shape = false;
    if (type == 0x3000u) refuse(name + ": a mesh is of a type the game stops on");
    if (type == 0x2000u) {
      if (!addr(at + 0x14, &target, "a mesh's envelope list")) refuse(name + ": an envelope mesh has no envelope list");
      envelopes = envelope_list(target, tree, name);
    } else if (type == 0x1000u) {
      if (!addr(at + 0x14, &target, "a mesh's shape set")) refuse(name + ": a shape mesh has no shape set (the game stops on that)");
      shape_set(target, &shape_vertices, &shape_normals);
      shape = true;
    } else if (addr(at + 0x14, &target, "a mesh's joint")) {
      if (!joint_of(target, tree)) refuse(name + ": a mesh is bound to something that is not a joint of its tree (the game stops on that)");
    }
    uint32_t list = 0;
    const bool has_list = addr(at + 0x10, &list, "a mesh's display list");
    if (lists) {
      if (!has_list) refuse(name + ": a mesh has a display list length and no display list");
      if (list & 31) note("mesh.list_unaligned");
      need(list, uint64_t(lists) * 32, "a mesh's display list");
      draw(list, uint64_t(lists) * 32, DrawRange::Model);
      if (shape) shape_display_list(format, list, lists * 32, shape_vertices, shape_normals, name);
      else display_list(format, list, lists * 32, type == 0x2000u, envelopes, name);
      ++out_->facts.display_lists;
      out_->facts.display_list_bytes += uint64_t(lists) * 32;
    }
    ++out_->facts.meshes;
  }

  // The envelope list: addresses of weight arrays, ended by an empty slot; each array (joint, weight)
  // pairs ended by an empty joint. Every joint is one of the mesh's own tree (pobj.c resolveEnvelope
  // stops the game on any other), and a blend of several needs each one's bind matrix (pobj.c
  // SetupEnvelopeModelMtx, ftparts.c).
  uint32_t envelope_list(uint32_t at, uint32_t tree, const std::string& name) {
    aligned(at, "an envelope list");
    uint32_t count = 0;
    for (;; ++count) {
      work();
      uint32_t weights;
      if (!addr(at + count * 4, &weights, "an envelope list")) break;
      if (count >= Limits::kEnvelopes) refuse(name + ": a mesh has more than " + std::to_string(Limits::kEnvelopes) + " envelopes");
      aligned(weights, "an envelope");
      uint32_t entries = 0;
      bool blended = false;
      for (;; ++entries) {
        work();
        uint32_t joint;
        if (!addr(weights + entries * 8, &joint, "an envelope")) break;
        if (entries >= Limits::kWeights) refuse(name + ": an envelope blends more than " + std::to_string(Limits::kWeights) + " joints");
        if (!joint_of(joint, tree)) refuse(name + ": an envelope names something that is not a joint of its tree (the game stops on that)");
        const float weight = finite(weights + entries * 8 + 4, "an envelope's weight");
        note("envelope.weight_out_of_unit", weight < 0.0f || weight > 1.001f);
        if (entries == 0) blended = weight < 1.0f - 1.1920929e-7f;
        uint32_t bind;
        if (blended && !addr(joint + 0x38, &bind, "a joint's bind matrix"))
          refuse(name + ": a mesh is skinned to a joint with no bind matrix (the game stops when it is drawn)");
      }
      if (!entries) refuse(name + ": an envelope names no joint (the game stops on that)");
      note("envelope.weights", entries);
      ++out_->facts.envelopes;
    }
    note("mesh.envelopes", count);
    return count;
  }

  // The vertex descriptor list of a mesh: entries of 0x18 bytes ended by attribute 0xFF.
  const VertexFormat& vertex_format(uint32_t at) {
    const auto known = formats_.find(at);
    if (known != formats_.end()) return known->second;
    aligned(at, "a vertex descriptor list");
    VertexFormat format;
    static const uint32_t kBytes[] = {1, 1, 2, 2, 4};
    for (uint32_t i = 0;; ++i) {
      work();
      const uint32_t e = at + i * 0x18;
      const uint32_t attribute = u32(e, "a vertex descriptor list");
      if (attribute == 0xFF) break;
      if (i >= Limits::kVertexAttributes) refuse("a vertex descriptor list does not end");
      need(e, 0x18, "a vertex descriptor");
      uint32_t slot;
      if (attribute <= 13 + 7 && attribute != 25) slot = attribute;
      else if (attribute == 25) slot = kSlotNrm;   // normal, binormal and tangent: GX's normal slot
      else refuse("a mesh has a vertex attribute the game does not draw");
      Attribute& a = format.slot[slot];
      if (a.present) refuse("a mesh lists a vertex attribute twice");
      a.present = true;
      a.type = u32(e + 4, "a vertex descriptor");
      a.count = u32(e + 8, "a vertex descriptor");
      a.format = u32(e + 0x0C, "a vertex descriptor");
      const uint32_t frac = u8(e + 0x10, "a vertex descriptor");
      a.stride = u16(e + 0x12, "a vertex descriptor");
      note_value("vertex.attr", attribute);
      note_value((std::string("vertex.type.") + std::to_string(slot)).c_str(), a.type);
      if (a.type < 1 || a.type > 3) refuse("a vertex attribute is neither direct nor indexed");
      if (slot < kSlotPos) {
        // A matrix index is one byte in the vertex, never an index into an array.
        if (a.type != 1) refuse("a matrix index attribute is not direct");
        a.direct = 1;
      } else if (slot == kSlotPos) {
        if (a.count > 1 || a.format > 4 || frac > 31) refuse("a position attribute has a format GX does not have");
        a.element = a.direct = kBytes[a.format] * (a.count ? 3 : 2);
        format.has_position = true;
      } else if (slot == kSlotNrm) {
        if (a.count > 2 || a.format > 4 || frac > 31) refuse("a normal attribute has a format GX does not have");
        if (attribute == 25 && a.count == 0) a.count = 1;
        a.element = kBytes[a.format] * (a.count == 1 ? 9 : 3);
        a.direct = kBytes[a.format] * (a.count ? 9 : 3);
      } else if (slot < kSlotTex0) {
        static const uint32_t kColor[] = {2, 3, 4, 2, 3, 4};
        if (a.count > 1 || a.format > 5) refuse("a color attribute has a format GX does not have");
        a.element = a.direct = kColor[a.format];
      } else {
        if (a.count > 1 || a.format > 4 || frac > 31) refuse("a texture coordinate attribute has a format GX does not have");
        a.element = a.direct = kBytes[a.format] * (a.count ? 2 : 1);
      }
      if (a.type != 1) {
        if (!addr(e + 0x14, &a.array, "a vertex array")) refuse("an indexed vertex attribute has no array");
        note_value("vertex.stride_lt_element", a.stride < a.element);
      } else {
        uint32_t unused;
        addr(e + 0x14, &unused, "a vertex array");
      }
      format.order[format.listed++] = slot;
    }
    if (!format.has_position) refuse("a mesh has no position attribute");
    return formats_.emplace(at, format).first->second;
  }

  // Every element an index reaches lies in the file.
  void index_reach(const Attribute& a, uint32_t largest, const char* what) const {
    need_bytes(a.array, uint64_t(largest) * a.stride + a.element, what);
    draw(a.array, uint64_t(largest) * a.stride + a.element, DrawRange::Model);
  }

  void vertex_color(uint32_t at, const Attribute& attr, uint32_t source, uint32_t size) {
    // The renderer receives a bounded stock copy of this list or array, with only color fields changed.
    constexpr uint32_t kColorSourceLimit = 512;
    const uint32_t length = attr.format == 2 ? 3 : attr.element;  // RGBX8 keeps stock padding
    if (size <= kColorSourceLimit && (attr.type == 1 || attr.stride >= attr.element))
      draw_->push_back({at, length, 0xFF, DrawRange::Model, UINT32_MAX, DrawRange::Vertex,
                        source, size, uint8_t(attr.format)});
  }

  // A display list as GX runs it (the renderer: gx_core.cpp run_display_list, decode_run): draw
  // commands in vertex format 0 and NOP padding, nothing else; each primitive whole inside the list;
  // every index inside its array; a matrix index one of the matrices the mesh loads.
  void display_list(const VertexFormat& format, uint32_t list, uint32_t bytes, bool envelope, uint32_t envelopes,
                    const std::string& name) {
    uint32_t vertex = 0;
    for (const Attribute& a : format.slot) {
      if (!a.present) continue;
      if (a.type == 1) vertex += a.direct;
      else if (&a == &format.slot[kSlotNrm] && a.count == 2) vertex += a.type == 2 ? 3 : 6;   // three indices
      else vertex += a.type == 2 ? 1 : 2;
    }
    uint32_t largest[21] = {};
    bool used[21] = {};
    std::set<uint32_t> color_indices[2];
    uint32_t at = 0;
    while (at < bytes) {
      const uint8_t op = u8(list + at, "a display list");
      if (op == 0) { ++at; continue; }
      const uint8_t primitive = op & 0xF8;
      if (op < 0x80 || op >= 0xC0 || primitive == 0x88)
        refuse(name + ": a display list holds something that is not a draw command");
      if (op & 7) refuse(name + ": a display list draws in a vertex format the mesh does not set");
      if (at + 3 > bytes) refuse(name + ": a display list's last command is cut short");
      const uint32_t count = u16(list + at + 1, "a display list");
      at += 3;
      if (uint64_t(count) * vertex > bytes - at) refuse(name + ": a display list's primitive runs past the list");
      work(count);
      out_->facts.vertices += count;
      for (uint32_t v = 0; v < count; ++v) {
        uint32_t p = list + at + v * vertex;
        for (uint32_t slot = 0; slot < 21; ++slot) {
          const Attribute& a = format.slot[slot];
          if (!a.present) continue;
          if (a.type == 1) {
            if (typed_draw_ && slot >= kSlotClr0 && slot < kSlotTex0) vertex_color(p, a, list, bytes);
            if (slot < kSlotPos) {
              const uint32_t index = d_[p];
              if (slot == kSlotPosMtx) {
                // GX's ten position matrices are 0, 3, ... 27; an envelope mesh loads one per envelope.
                if (index % 3 || index > 27 || (envelope && index / 3 >= std::max(envelopes, 1u)))
                  refuse(name + ": a vertex names a position matrix its mesh does not load");
              } else if (index % 3 || index < 30 || index > 60) {
                refuse(name + ": a vertex names a texture matrix GX does not have");
              }
            }
            p += a.direct;
            continue;
          }
          const uint32_t runs = (slot == kSlotNrm && a.count == 2) ? 3 : 1;
          for (uint32_t r = 0; r < runs; ++r) {
            const uint32_t index = a.type == 2 ? d_[p] : uint32_t(d_[p] << 8 | d_[p + 1]);
            if (typed_draw_ && slot >= kSlotClr0 && slot < kSlotTex0) color_indices[slot - kSlotClr0].insert(index);
            p += a.type == 2 ? 1 : 2;
            largest[slot] = std::max(largest[slot], index);
            used[slot] = true;
          }
        }
      }
      at += count * vertex;
    }
    for (uint32_t slot = 0; slot < 21; ++slot)
      if (used[slot]) index_reach(format.slot[slot], largest[slot], "a vertex array (by the largest index a display list uses)");
    if (typed_draw_) for (uint32_t slot = kSlotClr0; slot < kSlotTex0; ++slot) {
      const auto& a = format.slot[slot];
      if (!used[slot] || uint64_t(largest[slot]) * a.stride + a.element > UINT32_MAX) continue;
      for (uint32_t index : color_indices[slot - kSlotClr0])
        vertex_color(a.array + index * a.stride, a, a.array, largest[slot] * a.stride + a.element);
    }
  }

  // A shape set (pobj.c loadShapeSetDesc, drawShapeAnim): key shapes as index arrays into a position
  // array and, when it has one, a normal array; the game blends them into buffers of 2000 entries.
  void shape_set(uint32_t at, uint32_t* vertices, uint32_t* normals) {
    work();
    aligned(at, "a shape set");
    need(at, 0x1C, "a shape set");
    const uint32_t flags = u16(at, "a shape set"), shapes = u16(at + 2, "a shape set");
    const uint32_t vertex_count = u32(at + 4, "a shape set"), normal_count = u32(at + 0x10, "a shape set");
    note_value("shape.flags", flags);
    // Averaged (1) and not additive (2): the additive kind reads one shape more than it counts and
    // writes blend weights by animation track number (pobj.c). Retail: 1 and 5.
    if ((flags & 3) != 1 || (flags & ~5u)) refuse("a shape set is not the averaged kind the game's own files use");
    if (!shapes || shapes > Limits::kShapes) refuse("a shape set's shape count is out of range");
    if (!vertex_count || vertex_count > Limits::kShapeVertices) refuse("a shape set has more vertices than the game's buffer holds");
    static const uint32_t kBytes[] = {1, 1, 2, 2, 4};
    auto arrays = [&](uint32_t descriptor_field, uint32_t list_field, uint32_t count, bool normal, uint32_t* triple) {
      uint32_t descriptor, list;
      if (!addr(at + descriptor_field, &descriptor, "a shape set's descriptor")) refuse("a shape set has no array descriptor");
      need(descriptor, 0x18, "a shape set's descriptor");
      const uint32_t attribute = u32(descriptor, "a shape set's descriptor"), type = u32(descriptor + 4, "a shape set's descriptor");
      const uint32_t components = u32(descriptor + 8, "a shape set's descriptor"), format = u32(descriptor + 0x0C, "a shape set's descriptor");
      const uint32_t frac = u8(descriptor + 0x10, "a shape set's descriptor"), stride = u16(descriptor + 0x12, "a shape set's descriptor");
      if (format > 4 || frac > 30 || type < 1 || type > 3) refuse("a shape set's array has a format the game stops on");
      uint32_t element;
      if (!normal) {
        if (attribute != 9 || components != 1) refuse("a shape set's positions are not three-component positions");
        element = kBytes[format] * 3;
      } else {
        if ((attribute != 10 && attribute != 25) || components != 0) refuse("a shape set's normals are not three-component normals");
        *triple = attribute == 25;
        element = kBytes[format] * (attribute == 25 ? 9 : 3);
      }
      uint32_t array;
      if (!addr(descriptor + 0x14, &array, "a shape set's array")) refuse("a shape set's array is missing");
      if (!addr(at + list_field, &list, "a shape set's index lists")) refuse("a shape set has no index lists");
      aligned(list, "a shape set's index lists");
      const uint32_t width = type == 3 ? 2 : 1;
      uint32_t largest = 0;
      for (uint32_t s = 0; s < shapes; ++s) {
        uint32_t indices;
        if (!addr(list + s * 4, &indices, "a shape's index list")) refuse("a shape has no index list");
        need(indices, uint64_t(count) * width, "a shape's index list");
        work(count);
        for (uint32_t i = 0; i < count; ++i)
          largest = std::max(largest, width == 2 ? uint32_t(d_[indices + i * 2] << 8 | d_[indices + i * 2 + 1]) : uint32_t(d_[indices + i]));
      }
      need_bytes(array, uint64_t(largest) * stride + element, "a shape set's array (by the largest index a shape uses)");
    };
    uint32_t triple = 0;
    arrays(8, 0x0C, vertex_count, false, &triple);
    uint32_t descriptor;
    if (addr(at + 0x14, &descriptor, "a shape set's normal descriptor")) {
      if (normal_count > Limits::kShapeNormals) refuse("a shape set has more normals than the game's buffer holds");
      arrays(0x14, 0x18, normal_count, true, &triple);
      if (triple && uint64_t(normal_count) * 3 > Limits::kShapeNormals) refuse("a shape set has more normals than the game's buffer holds");
      *normals = triple ? normal_count * 3 : normal_count;
    } else {
      if (normal_count) refuse("a shape set counts normals and has no normal array");
      *normals = 0;
    }
    *vertices = vertex_count;
    ++out_->facts.shape_sets;
  }

  // A shape mesh's display list, as the game itself reads it (pobj.c interpretShapeAnimDisplayList):
  // by the descriptor list's order, positions and normals always as indices into the blended buffers.
  void shape_display_list(const VertexFormat& format, uint32_t list, uint32_t bytes, uint32_t vertices, uint32_t normals,
                          const std::string& name) {
    uint32_t largest[21] = {};
    bool used[21] = {};
    uint32_t at = 0;
    while (at + 3 < bytes) {
      const uint8_t op = u8(list + at, "a display list");
      if ((op & 0xF8) == 0) break;
      if (op < 0x80 || op >= 0xC0 || (op & 0xF8) == 0x88) refuse(name + ": a display list holds something that is not a draw command");
      if (op & 7) refuse(name + ": a display list draws in a vertex format the mesh does not set");
      const uint32_t count = u16(list + at + 1, "a display list");
      at += 3;
      work(count);
      out_->facts.vertices += count;
      for (uint32_t v = 0; v < count; ++v) {
        for (uint32_t k = 0; k < format.listed; ++k) {
          const uint32_t slot = format.order[k];
          const Attribute& a = format.slot[slot];
          if (at >= bytes) refuse(name + ": a display list's primitive runs past the list");
          uint32_t index = u8(list + at, "a display list");
          ++at;
          auto wide = [&] {
            if (at >= bytes) refuse(name + ": a display list's primitive runs past the list");
            index = index << 8 | u8(list + at, "a display list");
            ++at;
          };
          if (slot < kSlotPos) continue;
          if (slot == kSlotPos || slot == kSlotNrm) {
            if (a.type == 3) wide();
            if (slot == kSlotPos ? index >= vertices
                                 : (a.count ? uint64_t(index) * 3 + 2 >= normals : index >= normals))
              refuse(name + ": a shape mesh's display list names a vertex its shape set does not have");
            continue;
          }
          if (a.type == 3) wide();
          if (a.type != 1) {
            largest[slot] = std::max(largest[slot], index);
            used[slot] = true;
          } else if (slot < kSlotTex0) {
            // A direct color: its remaining bytes.
            const uint32_t more = a.direct - 1;
            if (more > bytes - at) refuse(name + ": a display list's primitive runs past the list");
            at += more;
          } else {
            refuse(name + ": a shape mesh has direct texture coordinates");
          }
        }
      }
    }
    for (uint32_t slot = 0; slot < 21; ++slot)
      if (used[slot]) index_reach(format.slot[slot], largest[slot], "a vertex array (by the largest index a display list uses)");
  }

  // ---- animations (aobj.c HSD_AObjLoadDesc, fobj.c) ----
  void animation(uint32_t at, Owner owner) {
    aligned(at, "an animation");
    need(at, 0x10, "an animation");
    if (!fresh(kAnimation, at, uint32_t(owner) + 1)) return;
    work();
    const uint32_t flags = u32(at, "an animation");
    note_value("anim.flags", flags);
    if (flags & ~0x7C000000u) refuse("an animation has a flag the game does not have (" + hex(flags & ~0x7C000000u) + ")");
    real(at + 4, "an animation's length");
    uint32_t target;
    // A joint the animation names: the game loads it as a joint tree when it has not been loaded.
    if (kind_ == Kind::Costume) none(at + 0x0C, "an animation's joint");
    else if (addr(at + 0x0C, &target, "an animation's joint")) animated_joints_.push_back(target);
    uint32_t count = 0;
    if (!addr(at + 8, &target, "an animation's tracks")) { ++out_->facts.animations; return; }
    for (uint32_t t = target;;) {
      if (++count > Limits::kTracks) refuse("an animation has more than " + std::to_string(Limits::kTracks) + " tracks");
      track(t, owner);
      uint32_t next;
      if (!addr(t, &next, "a track's next")) break;
      t = next;
    }
    note("anim.tracks", count);
    ++out_->facts.animations;
  }

  // One track: its key data read as the game's interpreter reads it (fobj.c FObjLoadData, FObjLoadWait),
  // every byte inside the track's own length.
  void track(uint32_t at, Owner owner) {
    work();
    aligned(at, "an animation track");
    need(at, 0x14, "an animation track");
    const uint32_t length = u32(at + 4, "an animation track");
    real(at + 8, "an animation track's start");
    const uint32_t type = u8(at + 0x0C, "an animation track");
    const uint32_t value_frac = u8(at + 0x0D, "an animation track"), slope_frac = u8(at + 0x0E, "an animation track");
    switch (owner) {
      case Owner::Joint:   // jobj.c JObjUpdateFunc: 1 to 12, 20 to 42, 50 to 57
        note_value("track.joint", type);
        if ((type > 12 && type < 20) || (type > 42 && type < 50) || type > 57) refuse("a joint animation has a track of an unknown kind");
        break;
      case Owner::Material: note_value("track.material", type); if (type > 13) refuse("a material animation has a track of an unknown kind"); break;
      case Owner::Texture:
        note_value("track.texture", type);
        if (type > 24) refuse("a texture animation has a track of an unknown kind");
        // TObjUpdateFunc ignores zero. A color track may be disabled, leaving
        // its static TEV color in use. Image, palette, and timing tracks stay put.
        if (draw_ && (!type || (type >= 12 && type <= 23))) {
          uint32_t keys;
          if (addr(at + 0x10, &keys, "an animation track's keys"))
            draw_->push_back({at + 0x0C, 1, 0, DrawRange::Color, keys});
        }
        break;
      case Owner::Shape: note_value("track.shape", type); if (type < 1 || type > 2) refuse("a shape animation has a track of an unknown kind"); break;
      case Owner::Light: note_value("track.light", type); if (type > 20) refuse("a light animation has a track of an unknown kind"); break;
    }
    // Kind 0 is no setting at all: every update function ignores it (model tools write it).
    ++out_->facts.tracks;
    uint32_t data;
    if (!addr(at + 0x10, &data, "an animation track's keys")) {
      if (length) refuse("an animation track has a length and no keys");
      return;
    }
    if (length > Limits::kTrackBytes) refuse("an animation track is longer than the check reads");
    need(data, length, "an animation track's keys");
    auto width = [](uint32_t frac) -> uint32_t {
      if (frac == 0) return 4;
      switch (frac & 0xE0) {
        case 0x20: case 0x40: return 2;
        case 0x60: case 0x80: return 1;
        default: return 0;
      }
    };
    const uint32_t value_bytes = width(value_frac), slope_bytes = width(slope_frac);
    // Stepped and linear unsigned TEV color samples. Keep all wait times,
    // operations, fractional precision, and any other track data at stock.
    bool typed_color = draw_ && owner == Owner::Texture && type >= 12 && type <= 23 && length <= 64 &&
                       ((value_frac & 0xE0) == 0x40 || (value_frac & 0xE0) == 0x80) && (value_frac & 31) <= 16;
    std::vector<DrawRange> color_values;
    uint32_t pos = 0, pack = 0, op = 0;
    auto take = [&](uint32_t count) {
      if (count > length - pos) refuse("an animation track's keys run past its length");
      pos += count;
    };
    auto next = [&]() -> uint8_t {
      if (pos >= length) refuse("an animation track's keys run past its length");
      return d_[data + pos++];
    };
    auto varint = [&](const char* what) {
      for (uint32_t i = 0;; ++i) {
        if (i >= 5) refuse(std::string("an animation track's ") + what + " does not end");
        if (!(next() & 0x80)) break;
      }
    };
    work(length / 2 + 1);
    while (pos < length) {
      if (pack == 0) {
        const uint8_t head = next();
        op = head & 0xF;
        // The count: three bits here, then seven a byte while the top bit is set.
        pack = ((head >> 4) & 7) + 1;
        if (head & 0x80) {
          for (uint32_t shift = 3;; shift += 7) {
            if (shift > 24) refuse("an animation track's key count does not end");
            const uint8_t byte = next();
            pack += uint32_t(byte & 0x7F) << shift;
            if (!(byte & 0x80)) break;
          }
        }
        note_value("track.op", op);
        // A key of no known kind carries no data: the interpreter stops on it and passes over the rest
        // of its run a frame at a time (fobj.c FObjLoadData).
        if (op < 1 || op > 6) { pack = 0; continue; }
        if (((op != 5) && !value_bytes) || ((op == 4 || op == 5) && !slope_bytes))
          refuse("an animation track's keys are in a number format the game does not read");
      }
      --pack;
      if (typed_color) {
        if (op == 1 || op == 2) {
          color_values.push_back({data + pos, value_bytes, 0xFF, DrawRange::Color, UINT32_MAX, DrawRange::KeyValue,
                                  data, length, uint8_t(value_frac & 31), uint8_t(type)});
        } else {
          typed_color = false;
        }
      }
      if (op == 5) { take(slope_bytes); continue; }   // a slope alone: the next key follows at once
      take(value_bytes);
      if (op == 4) take(slope_bytes);
      if (pos >= length) break;
      varint("wait");
    }
    if (typed_color) draw_->insert(draw_->end(), color_values.begin(), color_values.end());
  }

  // ---- material animations (jobj.c HSD_JObjAddAnimAll, dobj.c, mobj.c HSD_MObjAddAnim, tobj.c HSD_TObjAddAnim) ----
  void matanim_tree(uint32_t root, const std::string& name) {
    struct Item { uint32_t at, depth; };
    std::vector<Item> stack{{root, 0}};
    uint32_t count = 0;
    while (!stack.empty()) {
      const Item item = stack.back();
      stack.pop_back();
      work();
      aligned(item.at, "a material animation joint");
      need(item.at, 0x0C, "a material animation joint");
      if (!fresh(kMatAnimJoint, item.at)) refuse(name + ": a material animation joint is reached twice");
      if (++count > Limits::kStageJoints || item.depth > Limits::kJointDepth) refuse(name + ": its material animation tree is too large");
      uint32_t target;
      if (addr(item.at + 4, &target, "a material animation joint's next")) stack.push_back({target, item.depth});
      if (addr(item.at, &target, "a material animation joint's child")) stack.push_back({target, item.depth + 1});
      if (!addr(item.at + 8, &target, "a material animation joint's animation")) continue;
      uint32_t chain = 0;
      for (uint32_t m = target;;) {
        work();
        if (++chain > Limits::kStageDisplayObjects) refuse(name + ": a material animation list does not end");
        aligned(m, "a material animation");
        need(m, 0x10, "a material animation");
        if (fresh(kMatAnim, m)) {
          uint32_t part;
          if (addr(m + 4, &part, "a material animation's animation")) animation(part, Owner::Material);
          if (addr(m + 8, &part, "a material animation's texture animation")) texture_animations(part, name);
          // +0x0C, a render animation: the game never reads it (mobj.c HSD_MObjAddAnim).
        }
        uint32_t next;
        if (!addr(m, &next, "a material animation's next")) break;
        m = next;
      }
      note("matanim.chain", chain);
    }
  }

  void texture_animations(uint32_t first, const std::string& name) {
    uint32_t chain = 0;
    for (uint32_t t = first;;) {
      work();
      if (++chain > Limits::kChain) refuse(name + ": a texture animation list does not end");
      aligned(t, "a texture animation");
      need(t, 0x18, "a texture animation");
      if (fresh(kTexAnim, t)) {
        const uint32_t id = u32(t + 4, "a texture animation");
        note_value("texanim.id", id);
        if (id > 7) refuse(name + ": a texture animation names a texture map GX does not have");
        uint32_t part;
        if (addr(t + 8, &part, "a texture animation's animation")) animation(part, Owner::Texture);
        const uint32_t images = u16(t + 0x14, "a texture animation"), palettes = u16(t + 0x16, "a texture animation");
        if (images > Limits::kTableEntries || palettes > Limits::kTableEntries) refuse(name + ": a texture animation's table is too long");
        note("texanim.images", images);
        note("texanim.palettes", palettes);
        uint32_t table;
        // A table a model tool emptied: every image of no size. Its palettes have no entries either,
        // and none is loaded (the game leaves a texture whose image has no size before its palette).
        bool emptied = images != 0;
        if (addr(t + 0x0C, &table, "a texture animation's image table")) {
          aligned(table, "a texture animation's image table");
          for (uint32_t i = 0; i < images; ++i) {
            if (!addr(table + i * 4, &part, "a texture animation's image")) { emptied = false; continue; }
            image(part, true);   // one of no size is not loaded
            if (!sizeless_images_.count(part)) emptied = false;
          }
        } else if (images) {
          refuse(name + ": a texture animation counts images and has no table");
        }
        if (addr(t + 0x10, &table, "a texture animation's palette table")) {
          aligned(table, "a texture animation's palette table");
          for (uint32_t i = 0; i < palettes; ++i)
            if (addr(table + i * 4, &part, "a texture animation's palette")) palette(part, emptied);
        } else if (palettes) {
          refuse(name + ": a texture animation counts palettes and has no table");
        }
      }
      uint32_t next;
      if (!addr(t, &next, "a texture animation's next")) break;
      t = next;
    }
    note("texanim.chain", chain);
  }

  // A joint animation tree (a stage model's): child, next, the joint's animation.
  void animjoint_tree(uint32_t root, const std::string& name) {
    struct Item { uint32_t at, depth; };
    std::vector<Item> stack{{root, 0}};
    uint32_t count = 0;
    while (!stack.empty()) {
      const Item item = stack.back();
      stack.pop_back();
      work();
      aligned(item.at, "an animation joint");
      need(item.at, 0x14, "an animation joint");
      if (!fresh(kAnimJoint, item.at)) refuse(name + ": an animation joint is reached twice");
      if (++count > Limits::kStageJoints || item.depth > Limits::kJointDepth) refuse(name + ": its animation tree is too large");
      uint32_t target;
      if (addr(item.at + 4, &target, "an animation joint's next")) stack.push_back({target, item.depth});
      if (addr(item.at, &target, "an animation joint's child")) stack.push_back({target, item.depth + 1});
      if (addr(item.at + 8, &target, "an animation joint's animation")) animation(target, Owner::Joint);
      // +0x0C, a constraint animation: applied to a joint's constraints, and no joint here has one.
      note_value("animjoint.flags", u32(item.at + 0x10, "an animation joint"));
    }
  }

  // A shape animation tree: child, next, a list per display object of lists per mesh.
  void shapeanim_tree(uint32_t root, const std::string& name) {
    struct Item { uint32_t at, depth; };
    std::vector<Item> stack{{root, 0}};
    uint32_t count = 0;
    while (!stack.empty()) {
      const Item item = stack.back();
      stack.pop_back();
      work();
      aligned(item.at, "a shape animation joint");
      need(item.at, 0x0C, "a shape animation joint");
      if (!fresh(kShapeAnimJoint, item.at)) refuse(name + ": a shape animation joint is reached twice");
      if (++count > Limits::kStageJoints || item.depth > Limits::kJointDepth) refuse(name + ": its shape animation tree is too large");
      uint32_t target;
      if (addr(item.at + 4, &target, "a shape animation joint's next")) stack.push_back({target, item.depth});
      if (addr(item.at, &target, "a shape animation joint's child")) stack.push_back({target, item.depth + 1});
      if (!addr(item.at + 8, &target, "a shape animation joint's list")) continue;
      uint32_t outer = 0;
      for (uint32_t d = target;;) {
        work();
        if (++outer > Limits::kChain) refuse(name + ": a shape animation list does not end");
        aligned(d, "a shape animation list");
        need(d, 8, "a shape animation list");
        uint32_t shape;
        if (addr(d + 4, &shape, "a shape animation list")) {
          uint32_t inner = 0;
          for (uint32_t s = shape;;) {
            work();
            if (++inner > Limits::kChain) refuse(name + ": a shape animation list does not end");
            aligned(s, "a shape animation");
            need(s, 8, "a shape animation");
            uint32_t part;
            if (addr(s + 4, &part, "a shape animation's animation")) animation(part, Owner::Shape);
            uint32_t next;
            if (!addr(s, &next, "a shape animation's next")) break;
            s = next;
          }
        }
        uint32_t next;
        if (!addr(d, &next, "a shape animation list's next")) break;
        d = next;
      }
    }
  }

  // ---- a costume ----
  // The game asks a costume file for two roots by name (ft/ftdata.c): the fighter's joint tree and its
  // material animation tree; Jigglypuff's hats are joint trees too. Every root whose name says it is
  // one of those is checked as that. A root of any other name is data the game never asks a costume
  // for (m-ex's "mexCostume"): it is not read, here or there.
  void costume() {
    uint32_t trees = 0;
    for (const auto& r : roots_) {
      if (ends_with(r.first, "_matanim_joint")) { matanim_tree(r.second, r.first); continue; }
      if (!ends_with(r.first, "_joint")) { note("costume.other_root"); continue; }
      if (r.first.find("animjoint") != std::string::npos || r.first.find("matanim") != std::string::npos)
        refuse("root " + r.first + " is an animation the game never asks a costume for");
      joint_tree(r.second, r.first);
      ++trees;
    }
    if (!trees) refuse("it has no joint tree");
  }

  // ---- a stage ----
  void stage();
  void main_menu();
  void menu_names(uint32_t at, bool automatic);
  void select_menu(const char* symbol, uint32_t background);
  void fog(uint32_t at);
  void light_chain(uint32_t at, const std::string& name);
  void deferred() {
    for (const uint32_t joint : animated_joints_)
      if (!joint_tree_.count(joint)) joint_tree(joint, "a joint an animation names");
  }
  void anim_slots(uint32_t field, int kind, const std::string& name, bool has_joint = false, uint32_t joint = 0);
  void shape_pairing(uint32_t joint, uint32_t shape_joint, const std::string& name);
  int32_t collision(uint32_t at);
  void world_object(uint32_t at);
  void camera(uint32_t at);
  void light_list(uint32_t list, const std::string& name);
  void command_bank(uint32_t at);
  void texture_bank(uint32_t at);
};

void Walker::fog(uint32_t at) {
  aligned(at, "the menu fog");
  need(at, 0x14, "the menu fog");
  uint32_t adjustment;
  if (addr(at + 4, &adjustment, "the fog adjustment")) need(adjustment, 0x34, "the fog adjustment");
}

// Select-screen parts can supply only these fields. The other model descriptors
// remain in the mounted archive, including Slippi's stage-select overlay.
void Walker::select_menu(const char* symbol, uint32_t background) {
  uint32_t table, model, at;
  if (!root(symbol, &table)) refuse("the menu's scene table is missing");
  if (!addr(table + background, &model, "the menu's background")) refuse("the menu's background is missing");
  joint_tree(model, symbol);
  if (addr(table + background + 4, &at, "the background's joint animation")) animjoint_tree(at, symbol);
  if (addr(table + background + 8, &at, "the background's material animation")) matanim_tree(at, symbol);
  if (addr(table + background + 12, &at, "the background's shape animation")) {
    shapeanim_tree(at, symbol);
    shape_pairing(model, at, symbol);
  }
  if (!addr(table, &at, "the menu's camera")) refuse("the menu's camera is missing");
  camera(at);
  for (uint32_t field : {4u, 8u}) {
    if (!addr(table + field, &at, "the menu's light")) refuse("the menu's light is missing");
    light_chain(at, symbol);
  }
  if (!addr(table + 12, &at, "the menu's fog")) refuse("the menu's fog is missing");
  fog(at);
}

// MnMaAll exports the descriptors directly. The composite's root set is
// checked against the mounted archive before this walk.
void Walker::main_menu() {
  for (const auto& [name, at] : roots_) {
    if (ends_with(name, "_matanim_joint")) matanim_tree(at, name);
    else if (ends_with(name, "_shapeanim_joint")) shapeanim_tree(at, name);
    else if (ends_with(name, "_animjoint")) animjoint_tree(at, name);
    else if (ends_with(name, "_joint")) joint_tree(at, name);
    else if (name == "ScMenMain_cam_int1_camera") camera(at);
    else if (name == "ScMenMain_scene_lights") light_list(at, name);
    else if (name == "ScMenMain_fog") fog(at);
    else if (name == "mnNameAutoNameUs" || name == "mnNameAutoName") menu_names(at, true);
    else if (name == "mnNameRefuseNameUs" || name == "mnNameRefuseName") menu_names(at, false);
  }
  for (const auto& [name, at] : roots_) {
    if (!ends_with(name, "_shapeanim_joint")) continue;
    uint32_t model;
    const auto symbol = name.substr(0, name.size() - std::strlen("_shapeanim_joint")) + "_joint";
    if (root(symbol.c_str(), &model)) shape_pairing(model, at, name);
  }
}

// mnName_LoadArchiveNameLists caps the vector at 2047 entries. Random copies
// paired Shift-JIS bytes into a four-character name and retries names from its
// last five picks or the 120 saved names.
void Walker::menu_names(uint32_t at, bool automatic) {
  std::unordered_set<std::string> choices;
  for (uint32_t i = 0; i < 2047; ++i) {
    uint32_t name;
    if (!addr(at + i * 4, &name, "a menu name") || !u8(name, "a menu name")) break;
    uint32_t length = 0;
    while (u8(name + length, "a menu name")) {
      if (++length > 8) refuse("a menu name is longer than four characters");
    }
    if (automatic) {
      if (length & 1) refuse("an automatic menu name ends in half a character");
      choices.emplace(reinterpret_cast<const char*>(d_ + name), length);
    }
  }
  if (automatic && choices.size() <= 125) refuse("the Random name picker has too few distinct names");
}

// A stage model's animation lists (gr/ground.c): the address of a list of trees, ended by an empty slot.
void Walker::anim_slots(uint32_t field, int kind, const std::string& name, bool has_joint, uint32_t joint) {
  static const char* const kWhat[] = {"a model's joint animation list", "a model's material animation list", "a model's shape animation list"};
  uint32_t list;
  if (!addr(field, &list, kWhat[kind])) return;
  aligned(list, kWhat[kind]);
  for (uint32_t i = 0;; ++i) {
    work();
    if (i >= Limits::kAnimationList) refuse(name + ": an animation list does not end");
    uint32_t tree;
    if (!addr(list + i * 4, &tree, kWhat[kind])) break;
    if (kind == 0) { if (fresh(kAnimJoint, tree, 1)) animjoint_tree(tree, name); }
    else if (kind == 1) { if (fresh(kMatAnimJoint, tree, 1)) matanim_tree(tree, name); }
    else if (fresh(kShapeAnimJoint, tree, 1)) shapeanim_tree(tree, name);
    if (kind == 2 && has_joint) shape_pairing(joint, tree, name);
    note("stage.animlist", i + 1);
  }
}

// A shape animation tree laid over the model it animates, joint for joint and display object for
// display object, as the game does (jobj.c HSD_JObjAddAnimAll, dobj.c HSD_DObjAddAnim): where a display
// object gets a shape animation, the game stops unless every mesh of it is a shape mesh (pobj.c
// HSD_PObjAddAnim). Both trees were checked before; this only pairs them.
void Walker::shape_pairing(uint32_t joint, uint32_t shape_joint, const std::string& name) {
  struct Pair { uint32_t joint, shape; bool has_shape; };
  std::vector<Pair> stack{{joint, shape_joint, true}};
  while (!stack.empty()) {
    const Pair pair = stack.back();
    stack.pop_back();
    work();
    const uint32_t flags = u32(pair.joint + 4, "a joint");
    uint32_t list = 0, dobj = 0;
    const bool has_list = pair.has_shape && addr(pair.shape + 8, &list, "a shape animation joint's list");
    if (!(flags & (0x4000u | 0x20u)) && has_list && addr(pair.joint + 0x10, &dobj, "a joint's display object")) {
      bool more = true;
      for (uint32_t d = dobj, sd = list; more;) {
        work();
        uint32_t shape;
        if (addr(sd + 4, &shape, "a shape animation list")) {
          uint32_t mesh;
          for (bool any = addr(d + 0x0C, &mesh, "a display object's mesh"); any; any = addr(mesh + 4, &mesh, "a mesh's next")) {
            work();
            if ((u16(mesh + 0x0C, "a mesh") & 0x3000u) != 0x1000u)
              refuse(name + ": a shape animation is laid over a mesh that is not a shape mesh (the game stops on that)");
          }
        }
        more = addr(d + 4, &d, "a display object's next") && addr(sd, &sd, "a shape animation list's next");
      }
    }
    if (flags & 0x1000u) continue;
    // The children, and the shape animation joints beside them in order.
    uint32_t child, shape_child = 0;
    bool has = pair.has_shape && addr(pair.shape, &shape_child, "a shape animation joint's child");
    for (bool any = addr(pair.joint + 8, &child, "a joint's child"); any; any = addr(child + 0x0C, &child, "a joint's next")) {
      stack.push_back({child, shape_child, has});
      if (has) {
        uint32_t beside = 0;
        has = addr(shape_child + 4, &beside, "a shape animation joint's next");
        if (has) shape_child = beside;
      }
    }
  }
}

// A world object descriptor (a camera's or a light's position): a point and nothing else.
void Walker::world_object(uint32_t at) {
  aligned(at, "a position descriptor");
  need(at, 0x14, "a position descriptor");
  class_name(at, "a position descriptor's class name");
  for (uint32_t k = 4; k < 0x10; k += 4) real(at + k, "a position descriptor");
  none(at + 0x10, "a position descriptor's constraint");
}

// A camera descriptor (cobj.c HSD_CObjLoadDesc through lb_80013B14): perspective, frustum or orthographic.
void Walker::camera(uint32_t at) {
  if (!fresh(kCamera, at)) return;
  work();
  aligned(at, "a camera descriptor");
  need(at, 0x30, "a camera descriptor");
  class_name(at, "a camera descriptor's class name");
  const uint32_t projection = u16(at + 6, "a camera descriptor");
  note_value("camera.projection", projection);
  if (projection < 1 || projection > 3) refuse("a camera has an unknown projection");
  need(at, projection == 1 ? 0x38 : 0x40, "a camera descriptor");
  uint32_t target;
  if (addr(at + 0x18, &target, "a camera's position")) world_object(target);
  if (addr(at + 0x1C, &target, "a camera's interest")) world_object(target);
  real(at + 0x20, "a camera descriptor");
  if (addr(at + 0x24, &target, "a camera's up vector")) need(target, 12, "a camera's up vector");
  for (uint32_t k = 0x28; k < (projection == 1 ? 0x38u : 0x40u); k += 4) real(at + k, "a camera descriptor");
}

// A light list (gr/ground.c Ground_801C20E0, lb_80011AC4): slots ended by an empty one, each a light
// descriptor and its animation; the descriptors chain (lobj.c HSD_LObjLoadDesc, LObjLoad).
void Walker::light_list(uint32_t list, const std::string& name) {
  aligned(list, "a light list");
  for (uint32_t i = 0;; ++i) {
    work();
    if (i >= Limits::kChain) refuse(name + ": a light list does not end");
    uint32_t slot;
    if (!addr(list + i * 4, &slot, "a light list")) {
      if (i == 0 && kind_ == Kind::MainMenu) refuse("the menu's light list is empty");
      break;
    }
    aligned(slot, "a light");
    need(slot, 8, "a light");
    uint32_t target;
    if (!addr(slot, &target, "a light's descriptor")) refuse(name + ": a light has no descriptor");
    light_chain(target, name);
    // The animations: the address of a list, whose first entry the game takes (lb_80011AC4).
    uint32_t animations;
    if (addr(slot + 4, &animations, "a light's animation list") && addr(animations, &target, "a light's animation list")) {
      uint32_t anims = 0;
      for (uint32_t a = target;;) {
        work();
        if (++anims > Limits::kChain) refuse(name + ": a light animation list does not end");
        aligned(a, "a light animation");
        need(a, 0x10, "a light animation");
        uint32_t part;
        if (addr(a + 4, &part, "a light animation's animation")) animation(part, Owner::Light);
        for (uint32_t k = 8; k < 0x10; k += 4) {
          // A position animation: an animation and a constraint animation (wobj.h HSD_WObjAnim).
          if (!addr(a + k, &part, "a light's position animation")) continue;
          need(part, 8, "a light's position animation");
          uint32_t inner;
          if (addr(part, &inner, "a light's position animation")) animation(inner, Owner::Joint);
          // +4, a constraint animation: applied to the position's constraints, and none here has one.
        }
        uint32_t next;
        if (!addr(a, &next, "a light animation's next")) break;
        a = next;
      }
    }
  }
}

void Walker::light_chain(uint32_t first, const std::string& name) {
  uint32_t chain = 0;
  for (uint32_t l = first;;) {
    work();
    if (++chain > Limits::kChain) refuse(name + ": a light descriptor list does not end");
    aligned(l, "a light descriptor");
    need(l, 0x1C, "a light descriptor");
    if (fresh(kLight, l)) {
      class_name(l, "a light descriptor's class name");
      const uint32_t flags = u16(l + 8, "a light descriptor"), attenuation = u16(l + 0x0A, "a light descriptor");
      note_value("light.type", flags & 3);
      uint32_t part;
      if (addr(l + 0x10, &part, "a light's position")) world_object(part);
      if (addr(l + 0x14, &part, "a light's interest")) world_object(part);
      const uint32_t type = flags & 3;
      if (type >= 2) {
        // A point or spot light reads its attenuation block: raw coefficients (0x18) or a reference
        // distance block (point 0x0C, spot 0x14).
        if (!addr(l + 0x18, &part, "a light's attenuation")) refuse(name + ": a point or spot light has no attenuation data");
        need(part, attenuation ? 0x18 : type == 2 ? 0x0C : 0x14, "a light's attenuation");
      } else {
        addr(l + 0x18, &part, "a light's attenuation");
      }
    }
    uint32_t next;
    if (!addr(l + 4, &next, "a light descriptor's next")) break;
    l = next;
  }
}

void Walker::stage() {
  uint32_t head;
  if (!root("map_head", &head)) refuse("it has no stage map (map_head)");
  aligned(head, "the stage map");
  need(head, 0x30, "the stage map");
  uint32_t at, target;
  // Collision first: the map's model records name collision joints by number.
  int32_t collision_joints = 0;
  if (root("coll_data", &at)) collision_joints = collision(at);

  // General points (gr/ground.c Ground_801C34AC): per joint tree, pairs of (joint number, point id);
  // the game stores a joint under each id in a table of 261.
  int32_t count = int32_t(u32(head + 4, "the stage map"));
  if (count < 0 || count > 1024) refuse("the stage map's point table count is out of range");
  if (addr(head, &target, "the stage map's point tables")) {
    aligned(target, "the stage map's point tables");
    need(target, uint64_t(count) * 0x0C, "the stage map's point tables");
    for (int32_t i = 0; i < count; ++i) {
      const uint32_t entry = target + uint32_t(i) * 0x0C;
      uint32_t pairs;   // the entry's first word is a joint the game compares with, never follows
      const int32_t pair_count = int32_t(u32(entry + 8, "a point table"));
      if (pair_count < 0 || pair_count > 4096) refuse("a point table's count is out of range");
      if (!addr(entry + 4, &pairs, "a point table's pairs")) {
        if (pair_count) refuse("a point table counts pairs and has none");
        continue;
      }
      need(pairs, uint64_t(pair_count) * 4, "a point table's pairs");
      work(uint64_t(pair_count));
      for (int32_t k = 0; k < pair_count; ++k) {
        const int joint = int16_t(u16(pairs + uint32_t(k) * 4, "a point table")), id = int16_t(u16(pairs + uint32_t(k) * 4 + 2, "a point table"));
        note("stage.point_id", uint64_t(id < 0 ? 0xFFFF : id));
        if (joint < 0 || id < 0 || uint32_t(id) >= Limits::kStagePoints) refuse("a stage point's number is outside the game's table of 261");
      }
    }
  } else if (count) {
    refuse("the stage map counts point tables and has none");
  }

  // Models.
  uint32_t models;
  count = int32_t(u32(head + 0x0C, "the stage map"));
  if (!addr(head + 8, &models, "the stage map's model list")) refuse("the stage map has no model list");
  if (count < 0 || uint32_t(count) > Limits::kStageModels) refuse("the stage map lists more models than the check reads");
  aligned(models, "the stage map's model list");
  need(models, uint64_t(count) * 0x34, "the stage map's model list");
  note("stage.models", uint64_t(count));
  for (int32_t m = 0; m < count; ++m) {
    const uint32_t record = models + uint32_t(m) * 0x34;
    const std::string name = "model " + std::to_string(m);
    uint32_t model_joint = 0;
    const bool has_joint = addr(record, &model_joint, "a model's joint tree");
    if (has_joint) joint_tree(model_joint, name);
    anim_slots(record + 4, 0, name);
    anim_slots(record + 8, 1, name);
    anim_slots(record + 0x0C, 2, name, has_joint, model_joint);
    if (addr(record + 0x10, &target, "a model's camera")) camera(target);
    if (addr(record + 0x18, &target, "a model's light list")) light_list(target, name);
    if (addr(record + 0x1C, &target, "a model's fog")) {
      aligned(target, "a fog descriptor");
      need(target, 0x14, "a fog descriptor");
      note_value("fog.type", u32(target, "a fog descriptor"));
      real(target + 8, "a fog descriptor");
      real(target + 0x0C, "a fog descriptor");
      uint32_t adjust;
      if (addr(target + 4, &adjust, "a fog descriptor's adjustment")) need(adjust, 0x44, "a fog adjustment");
    }
    // Collision joints the model moves (gr/ground.c: mpLib_800552B0 by the entry's first number).
    const int32_t links = int32_t(u32(record + 0x24, "a model record"));
    if (links < 0 || links > 256) refuse(name + ": its collision link count is out of range");
    if (addr(record + 0x20, &target, "a model's collision links")) {
      need(target, uint64_t(links) * 6, "a model's collision links");
      for (int32_t i = 0; i < links; ++i) {
        const int joint = int16_t(u16(target + uint32_t(i) * 6, "a model's collision links"));
        if (joint < 0 || joint >= collision_joints) refuse(name + ": it moves a collision joint the stage does not have");
      }
    } else if (links) {
      refuse(name + ": it counts collision links and has none");
    }
    // Joints by number (gr/ground.c: Ground_801C3FA4; a number past the tree finds nothing).
    const int32_t numbers = int32_t(u32(record + 0x30, "a model record"));
    if (numbers < 0 || numbers > 4096) refuse(name + ": its joint number count is out of range");
    if (addr(record + 0x2C, &target, "a model's joint numbers")) need(target, uint64_t(numbers) * 2, "a model's joint numbers");
    else if (numbers) refuse(name + ": it counts joint numbers and has none");
    // +0x14 and +0x28: no reader was found in the game; where set they must be addresses in the file.
    addr(record + 0x14, &target, "a model record");
    addr(record + 0x28, &target, "a model record");
  }

  // Splines by number (gr/ground.c).
  count = int32_t(u32(head + 0x14, "the stage map"));
  if (count < 0 || count > 1024) refuse("the stage map's spline count is out of range");
  if (addr(head + 0x10, &target, "the stage map's splines")) {
    aligned(target, "the stage map's splines");
    need(target, uint64_t(count) * 4, "the stage map's splines");
    for (int32_t i = 0; i < count; ++i) {
      uint32_t one;
      if (addr(target + uint32_t(i) * 4, &one, "a stage spline")) spline(one);
    }
  } else if (count) {
    refuse("the stage map counts splines and has none");
  }
  // Light settings by descriptor (gr/ground.c find_light_override): (descriptor, three flags), 8 bytes.
  count = int32_t(u32(head + 0x1C, "the stage map"));
  if (count < 0 || count > 1024) refuse("the stage map's light setting count is out of range");
  if (addr(head + 0x18, &target, "the stage map's light settings")) {
    need(target, uint64_t(count) * 8, "the stage map's light settings");   // compared, never followed
  } else if (count) {
    refuse("the stage map counts light settings and has none");
  }
  // Shadow lights: (a light animation, a flag), 8 bytes.
  count = int32_t(u32(head + 0x24, "the stage map"));
  if (count < 0 || count > 1024) refuse("the stage map's shadow light count is out of range");
  if (addr(head + 0x20, &target, "the stage map's shadow lights")) {
    need(target, uint64_t(count) * 8, "the stage map's shadow lights");   // compared, never followed
    note("stage.shadow_lights", uint64_t(count));
  } else if (count) {
    refuse("the stage map counts shadow lights and has none");
  }
  // Materials whose draw flags the game sets when the file loads (gr/grdatfiles.c grDatFiles_801C6228:
  // it writes into the word at +4 of each).
  count = int32_t(u32(head + 0x2C, "the stage map"));
  if (count < 0 || count > 4096) refuse("the stage map's material list count is out of range");
  if (addr(head + 0x28, &target, "the stage map's material list")) {
    aligned(target, "the stage map's material list");
    need(target, uint64_t(count) * 4, "the stage map's material list");
    for (int32_t i = 0; i < count; ++i) {
      uint32_t one;
      if (addr(target + uint32_t(i) * 4, &one, "a listed material")) {
        aligned(one, "a listed material");
        need(one, 8, "a listed material");
      }
    }
  }

  if (root("map_ptcl", &at)) command_bank(at);
  if (root("map_texg", &at)) texture_bank(at);
  // The stage's own lights.
  if (root("map_plit", &at)) light_list(at, "the stage's lights");
  // The model the camera shake moves (gr/grlib.c): a joint tree and its animation lists.
  if (root("quake_model_set", &at)) {
    aligned(at, "the quake model");
    need(at, 0x10, "the quake model");
    if (addr(at, &target, "the quake model's joint tree")) joint_tree(target, "the quake model");
    // Four joint animations, taken by number with no test for an empty list.
    uint32_t list;
    if (!addr(at + 4, &list, "the quake model's animations")) refuse("the quake model has no animation list");
    aligned(list, "the quake model's animations");
    need(list, 16, "the quake model's animations");
    for (uint32_t i = 0; i < 4; ++i)
      if (addr(list + i * 4, &target, "the quake model's animations") && fresh(kAnimJoint, target, 1))
        animjoint_tree(target, "the quake model");
  }
}

// A stage's collision, as mp/mplib.c mpCollDataCheck reads it (mod_data_safety.h collision_valid).
int32_t Walker::collision(uint32_t coll) {
  aligned(coll, "the collision header");
  need(coll, 0x30, "the collision header");
  const int32_t vc = int32_t(u32(coll + 4, "collision")), lc = int32_t(u32(coll + 12, "collision")), jc = int32_t(u32(coll + 0x28, "collision"));
  if (vc < 0 || vc > 2048) refuse("its collision vertex count is out of range");
  if (lc < 0 || lc > 1536) refuse("its collision line count is out of range");
  if (jc < 1 || jc > 256) refuse("its collision joint count is out of range");
  uint32_t verts = 0, lines = 0, joints = 0;
  if (vc) { if (!addr(coll, &verts, "the collision vertices")) refuse("its collision has no vertex array"); need(verts, uint64_t(vc) * 8, "the collision vertices"); }
  if (lc) { if (!addr(coll + 8, &lines, "the collision lines")) refuse("its collision has no line array"); need(lines, uint64_t(lc) * 16, "the collision lines"); }
  if (!addr(coll + 0x24, &joints, "the collision joints")) refuse("its collision has no joint array");
  need(joints, uint64_t(jc) * 0x28, "the collision joints");
  auto s16 = [&](uint32_t at) { return int(int16_t(u16(at, "collision"))); };
  auto range_ok = [&](uint32_t at) {
    const int start = s16(at), count = s16(at + 2);
    return start >= 0 && count >= 0 && start + count <= lc;
  };
  for (uint32_t g = 0; g < 5; ++g)
    if (!range_ok(coll + 0x10 + g * 4)) refuse("a collision line group is out of range");
  for (int32_t j = 0; j < jc; ++j) {
    const uint32_t at = joints + uint32_t(j) * 0x28;
    for (uint32_t g = 0; g < 5; ++g)
      if (!range_ok(at + g * 4)) refuse("a collision joint's line group is out of range");
    const int start = s16(at + 0x24), count = s16(at + 0x26);
    if (start < 0 || count < 0 || start + count > vc) refuse("a collision joint's vertices are out of range");
  }
  work(uint64_t(lc));
  for (int32_t i = 0; i < lc; ++i) {
    const uint32_t at = lines + uint32_t(i) * 16;
    if (int(u16(at, "collision")) >= vc || int(u16(at + 2, "collision")) >= vc) refuse("a collision line names a vertex out of range");
    for (uint32_t k = 0; k < 4; ++k) {
      const int link = s16(at + 4 + k * 2);
      if (link != -1 && (link < 0 || link >= lc)) refuse("a collision line names a neighbor out of range");
    }
  }
  return jc;
}

// A particle command bank (particle.c; mod_data_safety.h command_bank_valid).
void Walker::command_bank(uint32_t bank) {
  need(bank, 12, "the particle command bank");
  const uint32_t version = u32(bank, "the particle command bank") >> 16;
  uint64_t first, count;
  if (version == 0) { first = 2; count = u32(bank + 4, "the particle command bank"); }
  else if (version >= 0x40 && version < 0x44) { first = 3; count = u32(bank + 8, "the particle command bank"); }
  else refuse("its particle command bank has an unknown version");
  need(bank, (first + count) * 4, "the particle command list");
  work(count);
  for (uint64_t i = 0; i < count; ++i) {
    const uint32_t entry = u32(bank + (first + i) * 4, "the particle command list");
    if (entry) need(uint64_t(bank) + entry, 0x40, "a particle command list");
  }
}

// A particle texture bank (particle.c psInitDataBankLocate; mod_data_safety.h texture_bank_valid).
void Walker::texture_bank(uint32_t bank) {
  need(bank, 4, "the particle texture bank");
  const uint64_t groups = u32(bank, "the particle texture bank");
  need(bank, (1 + groups) * 4, "the particle texture groups");
  work(groups);
  for (uint64_t i = 1; i <= groups; ++i) {
    const uint32_t offset = u32(bank + i * 4, "the particle texture groups");
    if (!offset) continue;
    const uint64_t group = uint64_t(bank) + offset;
    need(group, 0x18, "a particle texture group");
    const uint32_t g = uint32_t(group);
    const uint32_t count = u32(g, "a particle texture group"), format = u32(g + 4, "a particle texture group");
    const uint32_t width = u32(g + 0x0C, "a particle texture group"), height = u32(g + 0x10, "a particle texture group");
    const uint32_t palettes = u32(g + 0x14, "a particle texture group");
    const uint32_t palette_count = palettes >> 16, palette_flag = palettes & 0xFFFF;
    if (palette_count > 256) refuse("a particle texture group has more than 256 palettes");
    if (width > 4096 || height > 4096) refuse("a particle texture's size is out of range");
    const bool indexed = format == 8 || format == 9 || format == 10;
    const uint64_t entries = !indexed ? uint64_t(count)
                                      : (palette_flag & 1) ? uint64_t(count) + 1 : palette_count ? uint64_t(count) + palette_count : uint64_t(count) * 2;
    need(group + 0x18, entries * 4, "a particle texture table");
    const uint64_t image_bytes = gx_level_bytes(format, width, height);
    const uint64_t palette_bytes = format == 8 ? 32 : format == 9 ? 512 : format == 10 ? 32768 : 0;
    work(entries);
    for (uint64_t t = 0; t < entries; ++t) {
      const uint32_t entry = u32(group + 0x18 + t * 4, "a particle texture table");
      if (entry) need(uint64_t(bank) + entry, t < count ? image_bytes : palette_bytes, "a particle texture");
    }
  }
}

// ---- SHA-256 (FIPS 180-4), for the verdict memory's key ----
struct Sha256 {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  static uint32_t rotr(uint32_t x, int n) { return x >> n | x << (32 - n); }
  void block(const uint8_t* p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
      const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  std::string of(const uint8_t* data, size_t size) {
    size_t at = 0;
    for (; at + 64 <= size; at += 64) block(data + at);
    uint8_t tail[128] = {};
    const size_t rest = size - at;
    if (rest) std::memcpy(tail, data + at, rest);
    tail[rest] = 0x80;
    const size_t total = rest + 9 <= 64 ? 64 : 128;
    const uint64_t bits = uint64_t(size) * 8;
    for (int i = 0; i < 8; ++i) tail[total - 1 - i] = uint8_t(bits >> (i * 8));
    block(tail);
    if (total == 128) block(tail + 64);
    std::string out(32, '\0');
    for (int i = 0; i < 8; ++i)
      for (int k = 0; k < 4; ++k) out[size_t(i) * 4 + k] = char(h[i] >> (24 - k * 8));
    return out;
  }
};

}  // namespace

Verdict check(Kind kind, const uint8_t* bytes, size_t size, bool census) {
  Verdict verdict;
  try {
    if (!bytes) refuse("there is no file");
    Walker(kind, bytes, size, &verdict, census).run();
    verdict.ok = true;
  } catch (const Refusal& refusal) {
    verdict.reason = refusal.why;
  } catch (const std::bad_alloc&) {
    verdict.reason = "there is not enough memory to check it";
  } catch (...) {
    verdict.reason = "the check could not finish";
  }
  if (!verdict.ok && verdict.reason.empty()) verdict.reason = "the check could not finish";
  return verdict;
}

Verdict effect_draw_ranges(const std::vector<uint8_t>& bytes, uint32_t joint, uint32_t anim,
                           uint32_t material_anim, bool article, std::vector<DrawRange>* ranges, bool typed) {
  Verdict verdict;
  ranges->clear();
  try {
    // Article meshes use the stricter costume rules and have no editable joint animation.
    const Kind kind = article ? Kind::Costume : Kind::Stage;
    Walker(kind, bytes.data(), bytes.size(), &verdict, false).effect(joint, anim, material_anim, ranges, typed);
    verdict.ok = true;
  } catch (const Refusal& refusal) {
    verdict.reason = refusal.why;
  } catch (...) {
    verdict.reason = "the model check could not finish";
  }
  return verdict;
}

namespace {
struct Memory {
  std::mutex mutex;
  struct Entry { std::string key; bool ok; std::string reason; };
  std::list<Entry> order;   // most recently asked first
  std::unordered_map<std::string, std::list<Entry>::iterator> index;
  uint64_t checked = 0, remembered = 0;
};
Memory& memory() {
  static Memory m;
  return m;
}
constexpr size_t kRemembered = 512;

// The key of a file's content: the system's SHA-256 where there is one (it uses the processor's own
// instructions), else the one above.
std::string content_key(Kind kind, const std::vector<uint8_t>& bytes) {
  std::string key(1, static_cast<char>(kind));
#ifdef _WIN32
  uint8_t digest[32] = {};
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  if (bytes.size() <= 0xFFFFFFFFull && BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
    const NTSTATUS status = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()), (ULONG)bytes.size(), digest, sizeof digest);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status >= 0) return key + std::string(reinterpret_cast<const char*>(digest), sizeof digest);
  }
#endif
  return key + Sha256().of(bytes.data(), bytes.size());
}
}  // namespace

bool usable(Kind kind, const std::vector<uint8_t>& bytes, std::string* why) {
  const std::string key = content_key(kind, bytes);
  Memory& m = memory();
  {
    std::lock_guard<std::mutex> lock(m.mutex);
    const auto it = m.index.find(key);
    if (it != m.index.end()) {
      m.order.splice(m.order.begin(), m.order, it->second);
      ++m.remembered;
      if (why && !it->second->ok) *why = it->second->reason;
      return it->second->ok;
    }
  }
  const Verdict verdict = check(kind, bytes.data(), bytes.size());
  {
    std::lock_guard<std::mutex> lock(m.mutex);
    ++m.checked;
    if (!m.index.count(key)) {
      m.order.push_front({key, verdict.ok, verdict.reason});
      m.index[key] = m.order.begin();
      if (m.order.size() > kRemembered) {
        m.index.erase(m.order.back().key);
        m.order.pop_back();
      }
    }
  }
  if (why && !verdict.ok) *why = verdict.reason;
  return verdict.ok;
}

std::vector<uint8_t> fit_costume_textures(const std::vector<uint8_t>& bytes, const std::string& refusal) {
  if (refusal.rfind("an image's size is out of range", 0) != 0) return {};
  try {
    LargeImages images;
    Verdict source;
    Walker(Kind::Costume, bytes.data(), bytes.size(), &source, false).run(&images);
    if (images.empty()) return {};
    // Keep every offset and the file size. Fit whole RGBA8 tiles into the original
    // allocation. Bound decoding even when many descriptors share or overlap data.
    auto result = bytes;
    uint32_t budget = 4096 * 4096;
    for (const auto& [offset, image] : images) {
      const auto w = image.width, h = image.height;
      if (w * h > budget || image.bytes < 64) return {};
      budget -= w * h;
      uint32_t scale = (std::max(w, h) + Limits::kImageSide - 1) / Limits::kImageSide;
      uint32_t width, height;
      do {
        width = std::max(4u, w / scale / 4 * 4);
        height = std::max(4u, h / scale / 4 * 4);
        ++scale;
      } while (width * height * 4 > image.bytes);
      std::vector<uint8_t> pixels;
      gx::decode_texture(bytes.data() + 0x20 + offset, w, h, image.format, nullptr, 0, pixels);
      const auto tiles = gx_rgba8(box_resize(pixels.data(), w, h, width, height), width, height);
      std::copy(tiles.begin(), tiles.end(), result.begin() + 0x20 + offset);
      for (uint32_t at : image.descriptors) {
        auto* desc = result.data() + 0x20 + at;
        desc[4] = uint8_t(width >> 8); desc[5] = uint8_t(width);
        desc[6] = uint8_t(height >> 8); desc[7] = uint8_t(height);
        desc[11] = 6;  // GX_TF_RGBA8
      }
    }
    if (usable(Kind::Costume, result)) return result;
  } catch (...) {
    // Invalid source or no room for a working copy. Keep the original refusal.
  }
  return {};
}

void usable_counts(uint64_t* checked, uint64_t* remembered) {
  Memory& m = memory();
  std::lock_guard<std::mutex> lock(m.mutex);
  if (checked) *checked = m.checked;
  if (remembered) *remembered = m.remembered;
}

}  // namespace host::model_check
