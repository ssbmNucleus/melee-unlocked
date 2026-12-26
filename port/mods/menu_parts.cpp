// Display-only extracts from menu archives. SPDX-License-Identifier: GPL-3.0-or-later
#include "menu_parts.h"

#include "dat_archive_normalize.h"
#include "gx_texture.h"
#include "menu_archives.h"
#include "model_check.h"
#include "slippi_hsd_links.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace host::menu_mods {
namespace {

constexpr uint32_t kAbsent = UINT32_MAX;

uint32_t be32(const uint8_t* p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

void put32(uint8_t* p, uint32_t v) {
  p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}

void word(std::vector<uint8_t>& bytes, uint32_t value) {
  const auto at = bytes.size();
  bytes.resize(at + 4);
  put32(bytes.data() + at, value);
}

// Archive pointers are offsets from the data block. A zero can be a relocated pointer.
class Dat {
public:
  explicit Dat(const std::vector<uint8_t>& file) : file(file) {
    std::vector<std::string> public_names, external_names;
    if (!dat_archive::archive_names(file, &public_names, &external_names, nullptr)) return;
    size = be32(&file[4]);
    root_at = 32 + size + be32(&file[8]) * 4;
    names_at = root_at + (be32(&file[12]) + be32(&file[16])) * 8;
    for (uint32_t at = 32 + size; at < root_at; at += 4)
      relocs.insert(be32(&file[at]));
  }

  uint32_t root(const char* name) const {
    if (!size) return kAbsent;
    for (uint32_t i = 0; i < be32(&file[12]); ++i) {
      const uint8_t* e = &file[root_at + 8 * i];
      if (std::strcmp(name, reinterpret_cast<const char*>(&file[names_at + be32(e + 4)])) == 0)
        return be32(e);
    }
    return kAbsent;
  }

  bool contains(uint32_t at, uint32_t count) const { return at <= size && count <= size - at; }
  const uint8_t* data(uint32_t at) const { return file.data() + 32 + at; }
  uint32_t get(uint32_t at) const { return be32(data(at)); }
  uint32_t ptr(uint32_t at) const { return relocs.count(at) && get(at) < size ? get(at) : kAbsent; }

  const std::vector<uint8_t>& file;
  uint32_t size = 0, root_at = 0, names_at = 0;
  std::set<uint32_t> relocs;
};

class Edit {
public:
  explicit Edit(const Dat& base)
      : base(base), bytes(base.file.begin(), base.file.begin() + 32 + base.size), relocs(base.relocs) {}

  uint32_t append(const std::vector<uint8_t>& value) {
    bytes.resize((bytes.size() + 31) & ~size_t(31));
    const uint32_t at = uint32_t(bytes.size() - 32);
    bytes.insert(bytes.end(), value.begin(), value.end());
    return at;
  }

  void pointer(uint32_t at, uint32_t target) {
    put32(bytes.data() + 32 + at, target == kAbsent ? 0 : target);
    if (target == kAbsent) relocs.erase(at);
    else relocs.insert(at);
  }

  void scalar(uint32_t at, uint32_t value) {
    put32(bytes.data() + 32 + at, value);
  }

  bool finish(std::vector<uint8_t>* out) {
    const uint32_t size = uint32_t(bytes.size() - 32);
    const auto end = base.file.begin() + be32(base.file.data());
    if (bytes.size() + 4 * relocs.size() + (end - (base.file.begin() + base.root_at)) > kMaxBytes)
      return false;
    for (const uint32_t at : relocs) word(bytes, at);
    bytes.insert(bytes.end(), base.file.begin() + base.root_at, end);
    put32(bytes.data(), uint32_t(bytes.size()));
    put32(bytes.data() + 4, size);
    put32(bytes.data() + 8, uint32_t(relocs.size()));
    out->swap(bytes);
    return true;
  }

private:
  const Dat& base;
  std::vector<uint8_t> bytes;
  std::set<uint32_t> relocs;
};

// Nucleus --css-doors uses the 128x200 textures on this JOBJ tree. Identify the eight
// door faces by joint, so an unrelated texture of the same dimensions stays untouched.
constexpr uint32_t kImage = 0x4c, kPalette = 0x50;

struct TextureSlots {
  PartKind kind;
  const char* key;
  const char* name;
  uint32_t width, height;
  bool foreground;
  std::vector<unsigned> joints;
};

const TextureSlots kTextures[] = {
    {PartKind::Doors, "doors", "Doors", 128, 200, false, {138, 139, 146, 147, 154, 155, 162, 163}},
    // Nucleus --css-icons: the second DOBJ is the foreground tile. These are the 25 retail
    // fighter slots in JOBJ order, including the shared Zelda/Sheik tile. M-ex slots are separate.
    {PartKind::Icons, "icons", "Icons", 64, 56, true,
     {4, 6, 8, 10, 12, 14, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34}},
};

const TextureSlots* texture_spec(PartKind kind) {
  for (const auto& spec : kTextures)
    if (spec.kind == kind) return &spec;
  return nullptr;
}

uint32_t joint_texture(const Dat& dat, uint32_t joint, const TextureSlots& spec) {
  if (dat.get(joint + 4) & ((1 << 5) | (1 << 14))) return kAbsent;
  uint32_t dobj = dat.ptr(joint + 0x10);
  if (spec.foreground && dat.contains(dobj, 0x10)) dobj = dat.ptr(dobj + 4);
  if (!dat.contains(dobj, 0x10)) return kAbsent;
  const uint32_t material = dat.ptr(dobj + 8);
  if (!dat.contains(material, 0x18)) return kAbsent;
  const uint32_t texture = dat.ptr(material + 8);
  if (!dat.contains(texture, 0x5c)) return kAbsent;
  const uint32_t image = dat.ptr(texture + kImage);
  if (!dat.contains(image, 0x18) || dat.get(image + 4) != (spec.width << 16 | spec.height)) return kAbsent;
  return texture;
}

std::vector<uint32_t> find_nodes(const Dat& dat, uint32_t root, uint32_t child, uint32_t sibling,
                                 uint32_t size, const std::vector<unsigned>& indices) {
  std::vector<uint32_t> pending{root};
  std::set<uint32_t> seen;
  std::vector<uint32_t> slots(indices.size(), kAbsent);
  size_t next = 0;
  while (next < slots.size() && !pending.empty()) {
    const uint32_t joint = pending.back();
    pending.pop_back();
    if (joint == kAbsent) continue;
    if (!dat.contains(joint, size) || !seen.insert(joint).second || seen.size() > 1024) return {};
    pending.push_back(dat.ptr(joint + sibling));
    pending.push_back(dat.ptr(joint + child));
    if (seen.size() - 1 == indices[next]) {
      slots[next] = joint;
      ++next;
    }
  }
  return slots;
}

std::vector<uint32_t> texture_joints(const Dat& dat, const TextureSlots& spec, uint32_t model) {
  const auto root = dat.root("MnSelectChrDataTable");
  if (!dat.contains(root, model + 4)) return {};
  return find_nodes(dat, dat.ptr(root + model), 8, 12, 0x40, spec.joints);
}

std::vector<uint32_t> find_textures(const Dat& dat, const TextureSlots& spec, uint32_t model = 0x40) {
  auto nodes = texture_joints(dat, spec, model);
  for (auto& node : nodes)
    if (node != kAbsent) node = joint_texture(dat, node, spec);
  return nodes;
}

std::vector<uint32_t> icon_animation_nodes(const Dat& dat, const TextureSlots& spec, uint32_t field) {
  const auto root = dat.root("MnSelectChrDataTable");
  return dat.contains(root, field + 4) ? find_nodes(dat, dat.ptr(root + field), 0, 4, 12, spec.joints)
                                       : std::vector<uint32_t>();
}

struct IconFrames {
  uint32_t images = kAbsent, palettes = kAbsent, count = 0;
};

IconFrames icon_frames(const Dat& dat, uint32_t texture, uint32_t joint) {
  if (!dat.contains(joint, 12)) return {};
  const uint32_t first = dat.ptr(joint + 8);
  if (!dat.contains(first, 16)) return {};
  const uint32_t foreground = dat.ptr(first);
  if (!dat.contains(foreground, 16)) return {};
  uint32_t anim = dat.ptr(foreground + 8);
  for (unsigned i = 0; i < 16 && dat.contains(anim, 24); ++i, anim = dat.ptr(anim)) {
    if (dat.get(anim + 4) != dat.get(texture + 8)) continue;
    const uint32_t count = dat.get(anim + 20) >> 16, palettes = dat.get(anim + 20) & 0xffff;
    const uint32_t images = dat.ptr(anim + 12), colors = dat.ptr(anim + 16);
    if (count > 64 || !dat.contains(images, 4 * count)) return {};
    return {images, count == palettes && dat.contains(colors, 4 * palettes) ? colors : kAbsent, count};
  }
  return {};
}

// Match the retail fighter frame by image data, leaving the hidden/unlock frame alone.
bool fighter_frame(const Dat& base, const IconFrames& frames, uint32_t index, uint32_t texture) {
  const uint32_t image = base.ptr(frames.images + 4 * index);
  return base.contains(image, 24) && base.ptr(image) == base.ptr(base.ptr(texture + kImage));
}

void set_icon_frames(const Dat& base, Edit& edit, uint32_t static_texture, uint32_t anim_joint,
                     uint32_t desc, uint32_t palette) {
  const auto frames = icon_frames(base, static_texture, anim_joint);
  for (uint32_t index = 0; index < frames.count; ++index) {
    if (!fighter_frame(base, frames, index, static_texture)) continue;
    if (palette != kAbsent) {
      if (frames.palettes == kAbsent) continue;
      edit.pointer(frames.palettes + 4 * index, palette);
    }
    edit.pointer(frames.images + 4 * index, desc);
  }
}

uint32_t palette_entries(uint32_t format) {
  switch (format) {
  case 8: return 16;
  case 9: return 256;
  case 10: return 16384;
  default: return 0;
  }
}

uint32_t image_bytes(uint32_t width, uint32_t height, uint32_t format) {
  switch (format) {
  case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 8: case 9: case 10: case 14:
    return gx::texture_level_bytes(width, height, format);
  default: return 0;
  }
}

// Each record is a slot bitmask, format, palette format, then the GX image and optional palette.
// Dimensions come from the supported slots. The file holds no offsets into a source or a target.
struct Image {
  uint32_t format = 0, palette_format = 0;
  std::vector<uint8_t> pixels, palette;
};

std::optional<Image> get_image(const Dat& dat, uint32_t image, uint32_t palette, uint32_t width, uint32_t height) {
  if (!dat.contains(image, 0x18) || dat.get(image + 4) != (width << 16 | height)) return {};
  const uint32_t pixels = dat.ptr(image);
  Image out;
  out.format = dat.get(image + 8);
  const uint32_t size = image_bytes(width, height, out.format);
  if (!size || dat.get(image + 0x0c) || !dat.contains(pixels, size)) return {};
  out.pixels.assign(dat.data(pixels), dat.data(pixels) + size);
  if (const uint32_t entries = palette_entries(out.format)) {
    if (!dat.contains(palette, 0x10)) return {};
    out.palette_format = dat.get(palette + 4);
    const uint32_t count = dat.get(palette + 0x0c) >> 16;
    const uint32_t colors = dat.ptr(palette);
    if (out.palette_format > 2 || !count || count > entries || !dat.contains(colors, count * 2)) return {};
    out.palette.assign(dat.data(colors), dat.data(colors) + count * 2);
    out.palette.resize(entries * 2);
  }
  return out;
}

bool same_image(const Image& a, const Image& b, uint32_t width, uint32_t height, bool icons) {
  if (a.format == b.format && a.palette_format == b.palette_format && a.pixels == b.pixels && a.palette == b.palette)
    return true;
  std::vector<uint8_t> first, second;
  gx::decode_texture(a.pixels.data(), width, height, a.format, a.palette.empty() ? nullptr : a.palette.data(), a.palette_format, first);
  gx::decode_texture(b.pixels.data(), width, height, b.format, b.palette.empty() ? nullptr : b.palette.data(), b.palette_format, second);
  // One opaque texel rounded by one RGB5A3 color step can come from palette
  // re-encoding. Keep coherent recolors and every visible alpha change.
  bool allow_noise = icons && a.format == 9 && b.format == 9 && a.palette_format == 2 && b.palette_format == 2;
  for (size_t i = 0; i < first.size(); i += 4) {
    if ((!first[i + 3] && !second[i + 3]) || std::memcmp(&first[i], &second[i], 4) == 0) continue;
    if (!allow_noise || first[i + 3] != 255 || second[i + 3] != 255) return false;
    for (size_t channel = i; channel < i + 3; ++channel)
      if (std::abs(int(first[channel]) - int(second[channel])) > 9) return false;
    allow_noise = false;
  }
  return true;
}

void set_image(Edit& edit, uint32_t texture, uint32_t desc, uint32_t palette) {
  edit.pointer(texture + kImage, desc);
  edit.pointer(texture + kPalette, palette);
}

std::pair<uint32_t, uint32_t> append_image(Edit& edit, const Image& image, uint32_t width, uint32_t height) {
  const uint32_t pixels = edit.append(image.pixels);
  std::vector<uint8_t> desc(4, 0);
  word(desc, width << 16 | height);
  word(desc, image.format);
  desc.resize(0x18);
  const auto at = edit.append(desc);
  edit.pointer(at, pixels);
  if (image.palette.empty()) return {at, kAbsent};
  const auto colors = edit.append(image.palette);
  desc.assign(4, 0);
  word(desc, image.palette_format);
  word(desc, 0);
  word(desc, uint32_t(image.palette.size() / 2) << 16);
  const auto palette = edit.append(desc);
  edit.pointer(palette, colors);
  return {at, palette};
}

// A Doors record with the high bit set carries the closed panel's X and Y
// translation in place of the image formats. Texture records keep their layout.
constexpr uint32_t kDoorPosition = 1u << 31, kClosedPanels = 0x55;
constexpr uint32_t kDoorX = 0x2c, kDoorY = 0x30;

bool door_position(const Dat& dat, uint32_t joint) {
  return dat.contains(joint, 0x40) && !dat.relocs.count(joint + kDoorX) && !dat.relocs.count(joint + kDoorY);
}

bool finite_position(uint32_t value) {
  return (value & 0x7f800000) != 0x7f800000;  // IEEE 754 exponent for infinity or NaN
}

std::vector<uint8_t> extract_textures(const Dat& source, const Dat& retail, const TextureSlots& spec) {
  const auto from = find_textures(source, spec), base = find_textures(retail, spec);
  if (from.empty() || base.empty()) return {};
  const bool icons = spec.kind == PartKind::Icons;
  const auto from_anim = icons ? icon_animation_nodes(source, spec, 0x48) : std::vector<uint32_t>();
  const auto base_anim = icons ? icon_animation_nodes(retail, spec, 0x48) : std::vector<uint32_t>();
  std::map<std::tuple<uint32_t, uint32_t, uint32_t>, size_t> records;
  std::vector<uint8_t> out;
  for (size_t i = 0; i < from.size(); ++i) {
    if (from[i] == kAbsent || base[i] == kAbsent) continue;
    uint32_t desc = source.ptr(from[i] + kImage), palette = source.ptr(from[i] + kPalette);
    uint32_t base_desc = retail.ptr(base[i] + kImage), base_palette = retail.ptr(base[i] + kPalette);
    if (i < base_anim.size()) {
      const auto base_frames = icon_frames(retail, base[i], base_anim[i]);
      const auto frames = i < from_anim.size() ? icon_frames(source, from[i], from_anim[i]) : IconFrames{};
      for (uint32_t index = 0; index < base_frames.count; ++index) {
        if (!fighter_frame(retail, base_frames, index, base[i])) continue;
        base_desc = retail.ptr(base_frames.images + 4 * index);
        if (base_frames.palettes != kAbsent) base_palette = retail.ptr(base_frames.palettes + 4 * index);
        if (index < frames.count) {
          desc = source.ptr(frames.images + 4 * index);
          if (frames.palettes != kAbsent) palette = source.ptr(frames.palettes + 4 * index);
        }
        break;
      }
    }
    const auto image = get_image(source, desc, palette, spec.width, spec.height);
    const auto vanilla = get_image(retail, base_desc, base_palette, spec.width, spec.height);
    if (!image || !vanilla || same_image(*image, *vanilla, spec.width, spec.height, icons)) continue;
    const auto key = std::make_tuple(source.ptr(desc), source.get(desc + 8), palette);
    const auto [existing, inserted] = records.emplace(key, out.size());
    if (!inserted) {
      uint8_t* mask = &out[existing->second];
      put32(mask, be32(mask) | (1u << i));
      continue;
    }
    word(out, 1u << i);
    word(out, image->format);
    word(out, image->palette_format);
    out.insert(out.end(), image->pixels.begin(), image->pixels.end());
    out.insert(out.end(), image->palette.begin(), image->palette.end());
  }
  if (spec.kind == PartKind::Doors) {
    const auto source_joints = texture_joints(source, spec, 0x40);
    const auto retail_joints = texture_joints(retail, spec, 0x40);
    for (size_t i = 0; i < from.size(); ++i) {
      const uint32_t mask = 1u << i;
      if (!(mask & kClosedPanels) || from[i] == kAbsent || base[i] == kAbsent) continue;
      const auto joint = source_joints[i], original = retail_joints[i];
      if (!door_position(source, joint) || !door_position(retail, original)) continue;
      const auto x = source.get(joint + kDoorX), y = source.get(joint + kDoorY);
      if (!finite_position(x) || !finite_position(y) ||
          (x == retail.get(original + kDoorX) && y == retail.get(original + kDoorY))) continue;
      word(out, kDoorPosition | mask);
      word(out, x);
      word(out, y);
    }
  }
  return out;
}

bool apply_textures(const std::vector<uint8_t>& bytes, std::vector<uint8_t>* archive, const TextureSlots& spec) {
  const Dat base(*archive);
  const auto slots = find_textures(base, spec);
  if (slots.empty() || bytes.empty()) return false;
  const bool icons = spec.kind == PartKind::Icons;
  const auto single = icons ? find_textures(base, spec, 0x70) : std::vector<uint32_t>();
  const auto anim = icons ? icon_animation_nodes(base, spec, 0x48) : std::vector<uint32_t>();
  const auto single_anim = icons ? icon_animation_nodes(base, spec, 0x78) : std::vector<uint32_t>();
  const auto doors = icons ? std::vector<uint32_t>() : texture_joints(base, spec, 0x40);
  Edit edit(base);
  uint32_t seen = 0, moved = 0;
  for (size_t at = 0; at < bytes.size();) {
    if (bytes.size() - at < 12) return false;
    const uint32_t record = be32(&bytes[at]), first = be32(&bytes[at + 4]), second = be32(&bytes[at + 8]);
    at += 12;
    const uint32_t mask = record & ~kDoorPosition;
    if (record & kDoorPosition) {
      if (doors.empty() || !mask || (mask & ~kClosedPanels) || (mask & moved) ||
          !finite_position(first) || !finite_position(second)) return false;
      moved |= mask;
      for (size_t i = 0; i < doors.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        if (slots[i] == kAbsent || !door_position(base, doors[i])) return false;
        edit.scalar(doors[i] + kDoorX, first);
        edit.scalar(doors[i] + kDoorY, second);
      }
      continue;
    }
    const uint32_t format = first, palette_format = second;
    const uint32_t size = image_bytes(spec.width, spec.height, format), palette = palette_entries(format) * 2;
    if (!mask || (mask >> slots.size()) || (mask & seen) || !size || palette_format > 2 ||
        bytes.size() - at < size + palette) return false;
    seen |= mask;
    const Image image{format, palette_format, {bytes.data() + at, bytes.data() + at + size},
                      {bytes.data() + at + size, bytes.data() + at + size + palette}};
    const auto [desc, colors] = append_image(edit, image, spec.width, spec.height);
    for (size_t i = 0; i < slots.size(); ++i) {
      if (!(mask & (1u << i))) continue;
      if (slots[i] == kAbsent) return false;
      set_image(edit, slots[i], desc, colors);
      if (i < anim.size()) set_icon_frames(base, edit, slots[i], anim[i], desc, colors);
      if (i < single.size() && single[i] != kAbsent) {
        // The same fighter model can have an alternate resting image, such as an unlock tile.
        if (base.ptr(base.ptr(single[i] + kImage)) == base.ptr(base.ptr(slots[i] + kImage)))
          set_image(edit, single[i], desc, colors);
        if (i < single_anim.size()) set_icon_frames(base, edit, slots[i], single_anim[i], desc, colors);
      }
    }
    at += size + palette;
  }
  return edit.finish(archive);
}

namespace hsd = slippi::hsd;

struct SceneSlot {
  const char* name;
  uint32_t offset = 0;
  bool keep_if_absent = false;
};

struct SceneSpec {
  PartKind kind;
  const char* key;
  const char* name;
  const char* target;
  const char* table;
  std::vector<SceneSlot> slots;
};

std::vector<SceneSlot> select_scene(uint32_t model) {
  return {{"bg_model", model}, {"bg_anim", model + 4}, {"bg_matanim", model + 8}, {"bg_shapeanim", model + 12},
          {"bg_camera", 0, true}, {"bg_light1", 4, true}, {"bg_light2", 8, true}, {"bg_fog", 12, true}};
}

const SceneSpec kScenes[] = {
    {PartKind::Background, "css-bg", "Background", "MnSlChr.usd", "MnSelectChrDataTable",
     select_scene(0x10)},
    {PartKind::StageBackground, "sss-bg", "Stage Select Background", "MnSlMap.usd", "MnSelectStageDataTable",
     select_scene(0xb0)},
    {PartKind::MainMenu, "main", "Main Menu", "MnMaAll.usd", nullptr, {}},
};

const SceneSpec* scene_spec(PartKind kind) {
  for (const auto& spec : kScenes)
    if (spec.kind == kind) return &spec;
  return nullptr;
}

bool parse_scene(const std::vector<uint8_t>& bytes, hsd::Archive* out) {
  std::vector<std::string> roots, refs;
  return bytes.size() <= kMaxBytes && dat_archive::archive_names(bytes, &roots, &refs, nullptr) &&
         refs.empty() && std::adjacent_find(roots.begin(), roots.end()) == roots.end() &&
         hsd::Archive::parse(bytes.data(), bytes.size(), out, nullptr);
}

const hsd::Root* public_root(const hsd::Archive& archive, const char* name) {
  for (const auto& root : archive.roots)
    if (root.name == name) return &root;
  return nullptr;
}

const hsd::Pointer* get_pointer(const hsd::Extent& extent, uint32_t offset) {
  for (const auto& p : extent.pointers)
    if (p.field == offset) return &p;
  return nullptr;
}

void set_pointer(hsd::Extent& extent, uint32_t field, size_t target) {
  auto& pointers = extent.pointers;
  pointers.erase(std::remove_if(pointers.begin(), pointers.end(),
                                [&](const hsd::Pointer& p) { return p.field == field; }), pointers.end());
  std::fill_n(extent.data.begin() + field, 4, 0);
  if (target != SIZE_MAX) pointers.push_back({field, target});
}

std::vector<size_t> copy_extents(const hsd::Archive& from, std::vector<size_t> extents, hsd::Archive* to) {
  std::sort(extents.begin(), extents.end());
  std::vector<size_t> mapping(from.extents.size(), SIZE_MAX);
  for (size_t old : extents) {
    mapping[old] = to->extents.size();
    to->extents.push_back(from.extents[old]);
  }
  for (size_t old : extents)
    for (auto& pointer : to->extents[mapping[old]].pointers) pointer.target = mapping[pointer.target];
  return mapping;
}

// Compact a scene to the model/animation and camera/light/fog roots used by the
// screen. Slippi's archive model preserves texture alignment and rebases every link.
std::optional<hsd::Archive> scene_bundle(const hsd::Archive& from, const SceneSpec& spec) {
  const auto* table = public_root(from, spec.table);
  if (!table) return {};
  hsd::Archive part;
  std::vector<size_t> starts;
  for (const auto& slot : spec.slots) {
    const auto* pointer = get_pointer(from.extents[table->extent], slot.offset);
    if (!pointer) continue;
    part.roots.push_back({slot.name, pointer->target});
    starts.push_back(pointer->target);
  }
  if (part.roots.empty() || part.roots.front().name != spec.slots.front().name) return {};
  auto extents = from.reachable(starts);
  if (std::find(extents.begin(), extents.end(), table->extent) != extents.end()) return {};
  const auto mapping = copy_extents(from, std::move(extents), &part);
  for (auto& root : part.roots) root.extent = mapping[root.extent];
  return part;
}

std::vector<uint8_t> extract_scene(const std::vector<uint8_t>& source, const std::vector<uint8_t>& retail,
                                   const SceneSpec& spec) {
  hsd::Archive from, base;
  if (!parse_scene(source, &from) || !parse_scene(retail, &base)) return {};
  const auto part = scene_bundle(from, spec);
  if (!part) return {};
  const auto defaults = scene_bundle(base, spec);
  if (!defaults || hsd::same_structure(*part, *defaults)) return {};
  std::vector<uint8_t> result;
  if (!part->serialize(&result, nullptr) || result.size() > kMaxBytes) return {};
  return result;
}

bool apply_scene(const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& archive,
                 std::vector<uint8_t>* result, const SceneSpec& spec) {
  hsd::Archive base, part;
  if (!parse_scene(archive, &base) || !parse_scene(bytes, &part))
    return false;
  const auto* table = public_root(base, spec.table);
  if (!table || !public_root(part, spec.slots.front().name)) return false;
  const size_t start = base.extents.size();
  for (const auto& slot : spec.slots) {
    const auto* root = public_root(part, slot.name);
    if (!root && slot.keep_if_absent) continue;
    auto& desc = base.extents[table->extent];
    if (slot.offset + 4 > desc.len()) return false;
    set_pointer(desc, slot.offset, root ? start + root->extent : SIZE_MAX);
  }
  for (auto& extent : part.extents) {
    for (auto& pointer : extent.pointers) pointer.target += start;
    base.extents.push_back(std::move(extent));
  }
  return base.serialize(result, nullptr) && result->size() <= kMaxBytes;
}

// These model slots are the English main-menu family's art. Wording, list
// atlases and mixed preview tiles stay on the active menu, including Slippi's
// expanded cursor track. Joint numbers are preorder in each matching tree.
struct MainArt {
  const char* model;
  std::vector<unsigned> joints;
};

const MainArt kMainArt[] = {
    {"MenMainBack", {3, 7, 8, 9, 10, 11, 15, 16, 17, 18, 20, 21, 22, 31, 32, 34, 35, 36, 37, 38,
                     39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 53, 55, 56, 57, 59, 60, 61,
                     62, 63, 64, 65, 66, 67, 68, 69, 70, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81,
                     82, 83, 84, 86, 87, 88, 89, 93, 94, 95, 96, 97, 98, 99, 100, 101}},
    {"MenMainPanel", {1, 2, 3, 6, 7, 22, 24, 25, 40, 43, 60, 65, 77, 88, 89, 90, 98, 99, 100, 102, 103, 104, 105}},
    {"MenMainCursor", {2, 5, 6, 7, 8, 9, 11}},
    {"MenMainConTop", {15, 28, 30, 31, 32, 33, 34, 35, 38, 39}},
    {"MenMainCursorRl", {3, 6, 8, 14, 15, 16}},
    {"MenMainConEtNw", {1}},
    {"MenMainCursorIs", {4, 7, 8}},
    {"MenMainCursorSs", {3}},
};

// These are separate art or scene roots, with no wording or name lists.
constexpr const char* kMainArtModels[] = {
    "MenMainBaseEtNw", "MenMainSbaseEtNw", "MenMainSubEtNw", "MenMainBaseNmTp",
    "MenMainCursorB1", "MenMainCursorB3", "MenMainCursorVi", "MenMainMarkEv",
};
constexpr const char* kMainScene[] = {"ScMenMain_cam_int1_camera", "ScMenMain_scene_lights", "ScMenMain_fog"};

struct JointLayout {
  const char* suffix;
  uint32_t child, sibling, size;
};

constexpr JointLayout kJointLayouts[] = {
    {"_Top_joint", 8, 12, 0x40},
    {"_Top_animjoint", 0, 4, 0x14},
    {"_Top_matanim_joint", 0, 4, 0x0c},
    {"_Top_shapeanim_joint", 0, 4, 0x0c},
};

size_t target_at(const hsd::Extent& extent, uint32_t field) {
  const auto* p = get_pointer(extent, field);
  return p ? p->target : SIZE_MAX;
}

struct MainArtEdit {
  const hsd::Archive& pack;
  hsd::Archive& active;
  const std::vector<hsd::Digest> pack_hashes = hsd::extent_hashes(pack);
  const std::vector<hsd::Digest> active_hashes = hsd::extent_hashes(active);

  std::vector<std::pair<size_t, size_t>> roots;
  struct Joint { size_t from, to; JointLayout layout; };
  std::vector<Joint> joints;
  std::vector<size_t> joint_mapping = std::vector<size_t>(pack.extents.size(), SIZE_MAX);

  void root(const std::string& name) {
    for (size_t i = 0; i < active.roots.size(); ++i) {
      if (active.roots[i].name != name) continue;
      const auto* from = public_root(pack, name.c_str());
      if (from && pack_hashes[from->extent] != active_hashes[active.roots[i].extent])
        roots.push_back({from->extent, i});
      break;
    }
  }

  // Match both the child and sibling layout before using the stock art map.
  // Retain the active tree so the native menu still finds every label joint.
  void tree(const MainArt& art, const JointLayout& layout) {
    const auto name = std::string(art.model) + layout.suffix;
    const auto* from = public_root(pack, name.c_str());
    const auto* to = public_root(active, name.c_str());
    if (!from || !to) return;
    using Pair = std::pair<size_t, size_t>;
    std::vector<Pair> pending{{from->extent, to->extent}}, nodes;
    while (!pending.empty()) {
      const auto [a, b] = pending.back();
      pending.pop_back();
      if (a == SIZE_MAX && b == SIZE_MAX) continue;
      if (a == SIZE_MAX || b == SIZE_MAX || nodes.size() == 1024) return;
      const auto& src = pack.extents[a];
      const auto& dst = active.extents[b];
      if (src.len() < layout.size || dst.len() < layout.size) return;
      nodes.emplace_back(a, b);
      pending.emplace_back(target_at(src, layout.sibling), target_at(dst, layout.sibling));
      pending.emplace_back(target_at(src, layout.child), target_at(dst, layout.child));
    }
    for (const auto& [a, b] : nodes) joint_mapping[a] = b;
    for (const unsigned i : art.joints) {
      if (i >= nodes.size()) break;
      const auto [a, b] = nodes[i];
      const auto& src = pack.extents[a];
      const auto& dst = active.extents[b];
      const auto local_hash = [&](const hsd::Extent& e, const auto& hashes) {
        std::vector<std::pair<uint32_t, hsd::Digest>> children;
        for (const auto& p : e.pointers)
          if (p.field < layout.size && p.field != layout.child && p.field != layout.sibling)
            children.emplace_back(p.field, hashes[p.target]);
        return hsd::combine({e.data.begin(), e.data.begin() + layout.size}, children);
      };
      if (local_hash(src, pack_hashes) != local_hash(dst, active_hashes))
        joints.push_back({a, b, layout});
    }
  }

  bool apply() {
    std::vector<size_t> starts;
    const auto add_asset = [&](size_t id) {
      if (joint_mapping[id] == SIZE_MAX) starts.push_back(id);
    };
    for (const auto& [from, i] : roots) add_asset(from);
    for (const auto& [from, to, l] : joints)
      for (const auto& p : pack.extents[from].pointers)
        if (p.field < l.size && p.field != l.child && p.field != l.sibling) add_asset(p.target);

    // Skin weights and envelopes may point back to a joint in the model.
    // Rebase those links to the active tree instead of copying its nodes.
    auto imported = pack.reachable(starts, [&](size_t, const hsd::Pointer& p) {
      return joint_mapping[p.target] != SIZE_MAX;
    });
    std::sort(imported.begin(), imported.end());
    for (const size_t id : imported) {
      joint_mapping[id] = active.extents.size();
      active.extents.push_back(pack.extents[id]);
    }
    for (const size_t id : imported)
      for (auto& p : active.extents[joint_mapping[id]].pointers) p.target = joint_mapping[p.target];
    for (const auto& [from, i] : roots) active.roots[i].extent = joint_mapping[from];
    for (const auto& [from, to, l] : joints) {
      const auto& src = pack.extents[from];
      auto& dst = active.extents[to];
      std::copy_n(src.data.begin(), l.size, dst.data.begin());
      for (uint32_t f = 0; f + 4 <= l.size; f += 4) {
        if (f == l.child || f == l.sibling) continue;
        const auto id = target_at(src, f);
        if (id != SIZE_MAX || get_pointer(dst, f)) {
          // set_pointer zeroes the bytes even when removing a relocation.
          set_pointer(dst, f, id == SIZE_MAX ? SIZE_MAX : joint_mapping[id]);
          if (id == SIZE_MAX) std::copy_n(src.data.begin() + f, 4, dst.data.begin() + f);
        }
      }
    }
    return !roots.empty() || !joints.empty();
  }
};

bool apply_main(const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& base,
                std::vector<uint8_t>* result, std::string* why) {
  hsd::Archive active, pack;
  if (!check_screen("MnMaAll.usd", bytes, base, why) ||
      !model_check::usable(model_check::Kind::MainMenu, bytes, why) ||
      !parse_scene(bytes, &pack) || !parse_scene(base, &active)) return false;

  MainArtEdit edit{pack, active};
  for (const char* name : kMainScene) edit.root(name);
  for (const auto& layout : kJointLayouts) {
    for (const char* model : kMainArtModels) edit.root(std::string(model) + layout.suffix);
    for (const auto& art : kMainArt) edit.tree(art, layout);
  }
  if (!edit.apply()) {
    *result = base;
    return true;
  }
  const auto live = active.reachable_from_roots();
  std::vector<bool> used(active.extents.size());
  for (const auto id : live) used[id] = true;
  std::vector<size_t> unused;
  for (size_t id = 0; id < used.size(); ++id)
    if (!used[id]) unused.push_back(id);
  hsd::Error error;
  if (!active.remove_extents(unused, &error) || !active.serialize(result, &error)) {
    if (why) *why = "The menu art could not be composed: " + error.message;
    return false;
  }
  if (result->size() > kMaxBytes) {
    if (why) *why = "The composed main menu is too large.";
    return false;
  }
  return true;
}

}  // namespace

const char* part_name(PartKind kind) {
  if (const auto* spec = texture_spec(kind)) return spec->name;
  if (const auto* spec = scene_spec(kind)) return spec->name;
  return "";
}

const char* part_key(PartKind kind) {
  if (const auto* spec = texture_spec(kind)) return spec->key;
  if (const auto* spec = scene_spec(kind)) return spec->key;
  return "";
}

const char* part_target(PartKind kind) {
  if (texture_spec(kind)) return "MnSlChr.usd";
  if (const auto* spec = scene_spec(kind)) return spec->target;
  return "";
}

PartKind part_kind(const std::string& key) {
  for (const auto& spec : kTextures)
    if (key == spec.key) return spec.kind;
  for (const auto& spec : kScenes)
    if (key == spec.key) return spec.kind;
  return {};
}

std::vector<Part> extract_parts(const std::string& target, std::vector<uint8_t> source,
                                const std::vector<uint8_t>& retail, std::string* error) {
  if (!normalize(&source) || !check_screen(target, source, retail, error)) {
    if (error && error->empty()) *error = "This download is not a readable menu archive.";
    return {};
  }
  std::vector<Part> parts;
  const Dat from(source), base(retail);
  for (const auto& spec : kTextures) {
    if (target != part_target(spec.kind)) continue;
    auto bytes = extract_textures(from, base, spec);
    if (!bytes.empty()) parts.push_back({spec.kind, std::move(bytes)});
  }
  for (const auto& spec : kScenes) {
    if (target != spec.target) continue;
    if (spec.table) {
      auto bytes = extract_scene(source, retail, spec);
      if (!bytes.empty()) parts.push_back({spec.kind, std::move(bytes)});
    } else if (source != retail) {
      auto composed = retail;
      if (!apply_part({spec.kind, source}, &composed, error)) return {};
      if (composed != retail) parts.push_back({spec.kind, std::move(source)});
    }
  }
  auto composite = retail;
  for (const auto& part : parts)
    if (part.kind != PartKind::MainMenu && !apply_part(part, &composite, error)) return {};
  return parts;
}

bool apply_part(const Part& part, std::vector<uint8_t>* archive, std::string* error) {
  if (error) *error = "This menu part could not be read.";
  std::vector<uint8_t> composite;
  if (const auto* spec = texture_spec(part.kind)) {
    composite = *archive;
    if (!apply_textures(part.bytes, &composite, *spec) ||
        !check_screen(part_target(part.kind), composite, *archive, error)) return false;
  } else if (const auto* scene = scene_spec(part.kind)) {
    auto kind = model_check::Kind::MainMenu;
    if (!scene->table) {
      if (!apply_main(part.bytes, *archive, &composite, error)) return false;
    } else {
      kind = part.kind == PartKind::Background ? model_check::Kind::CharacterSelect : model_check::Kind::StageSelect;
      if (!apply_scene(part.bytes, *archive, &composite, *scene)) return false;
    }
    if (!model_check::usable(kind, composite, error)) return false;
  } else {
    return false;
  }
  archive->swap(composite);
  if (error) error->clear();
  return true;
}

}  // namespace host::menu_mods
