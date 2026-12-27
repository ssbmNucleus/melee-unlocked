// Compile the visual subset of an HSD model into bounded immediate-mode batches.
// The source archive, including its display lists, never enters the game.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "mod_data_safety.h"
#include "texture_pixels.h"
#include "../gx/gx_texture.h"
#include "../abi/mu_effect_mesh.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace host::cosmetics::effect_mesh {
using data_safety::Archive;
using Bytes = std::vector<uint8_t>;
constexpr uint32_t none = UINT32_MAX;
constexpr unsigned limit = 1024 * 1024;

inline void put(Bytes& b, size_t i, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) b[i++] = uint8_t(v >> s);
}

inline void append(Bytes& b, uint32_t v) {
  b.resize(b.size() + 4);
  put(b, b.size() - 4, v);
}

inline bool link(const Archive& a, uint64_t field, uint32_t& out) {
  if (a.pointer(field, &out)) return true;
  out = none;
  return a.bounds(field, 4) && !a.word(field);
}

// Enumerate draw calls in joint order. A repeated joint or list element
// cannot be a tree. Stop before following an instance, spline or particle.
inline bool draws(const Archive& a, uint32_t joint, std::vector<uint32_t>& out) {
  std::vector<uint32_t> stack{joint};
  std::set<uint32_t> seen;
  while (!stack.empty()) {
    const uint32_t j = stack.back();
    stack.pop_back();
    if (j == none) continue;
    uint32_t child, next, draw;
    if (!a.bounds(j, 64) || !seen.insert(j).second || seen.size() > 256 ||
        (a.word(j + 4) & 0x5020) || !link(a, j + 8, child) ||
        !link(a, j + 12, next) || !link(a, j + 16, draw)) return false;
    stack.push_back(next);
    stack.push_back(child);
    while (draw != none) {
      if (!a.bounds(draw, 16) || !seen.insert(draw).second || out.size() >= 64) return false;
      out.push_back(draw);
      if (!link(a, draw + 4, draw)) return false;
    }
  }
  return true;
}

using Matrix = std::array<float, 12>;
constexpr Matrix identity{1,0,0,0, 0,1,0,0, 0,0,1,0};

inline float number(unsigned bits) {
  float v;
  std::memcpy(&v, &bits, 4);
  return v;
}

struct Key {
  unsigned time, op;
  float value, slope;
};

struct Track {
  unsigned type, end;
  bool loop;
  int start;
  std::vector<Key> keys;

  // Packed values are little endian, unlike the descriptors. The high
  // nibble counts repeated opcodes. A slope alone consumes no time.
  bool decode(const uint8_t* p, unsigned length, unsigned value, unsigned slope) {
    const auto stop = p + length;
    auto integer = [&](unsigned& n) {
      n = 0;
      for (unsigned shift = 0; shift <= 14 && p < stop; shift += 7) {
        unsigned v = *p++;
        n |= (v & 127) << shift;
        if (!(v & 128)) return n <= 65535;
      }
      return false;
    };
    auto scalar = [&](unsigned format, float& x) {
      unsigned kind = format >> 5, size = !kind ? 4 : kind <= 2 ? 2 : 1;
      if (kind > 4 || (!kind && format) || size > unsigned(stop - p)) return false;
      unsigned v = 0;
      for (unsigned i = 0; i < size; ++i) v |= unsigned(*p++) << (8*i);
      int s = kind == 1 ? int(int16_t(v)) : kind == 3 ? int(int8_t(v)) : int(v);
      x = kind ? float(s) / float(1u << (format & 31)) : number(v);
      return x >= -4096 && x <= 4096;
    };
    unsigned time = 0, packed = 0, op = 0;
    while (p < stop) {
      if (!packed) {
        unsigned header;
        if (!integer(header)) return false;
        op = header & 15;
        packed = (header >> 4) + 1;
        if (!op || op > 6 || packed > 512 - keys.size()) return false;
      }
      --packed;
      Key key{time, op, 0, 0};
      if (op != 5 && !scalar(value, key.value)) return false;
      if ((op == 4 || op == 5) && !scalar(slope, key.slope)) return false;
      if (op == 5) {
        if (keys.empty()) return false;
        keys.back().op = 4;
        keys.back().slope = key.slope;
        continue;
      }
      keys.push_back(key);
      unsigned wait;
      if (p < stop) {
        if (!integer(wait)) return false;
        time += wait;
      }
    }
    return !packed && !keys.empty();
  }

  float sample(unsigned tick) const {
    const int t = start + int(loop ? tick % end : std::min(tick, end));
    if (t < 0) return keys.front().value;
    auto b = std::upper_bound(keys.begin(), keys.end(), unsigned(t),
                              [](unsigned x, const Key& k) { return x < k.time; });
    const auto& a = b[-1];
    if (b == keys.end() || a.op == 1 || a.op == 6) return a.value;
    const float dt = float(b->time - a.time), u = (t - a.time) / dt;
    const float delta = b->value - a.value;
    if (a.op == 2) return a.value + u * delta;
    return a.value + u*u*(3-2*u)*delta + dt*u*(1-u)*((1-u)*a.slope - u*b->slope);
  }
};

struct Curves {
  std::vector<Track> tracks;
  float get(unsigned type, unsigned tick, float fallback) const {
    for (const auto& track : tracks)
      if (track.type == type) return track.sample(tick);
    return fallback;
  }
};

struct Joint {
  unsigned parent, flags, offset;
  float srt[9];
  Curves curves;

  Matrix local(unsigned tick) const {
    auto get = [&](unsigned type, unsigned i) { return curves.get(type, tick, srt[i]); };
    const float x = get(1,0), y = get(2,1), z = get(3,2);
    const float cx = std::cos(x), cy = std::cos(y), cz = std::cos(z);
    const float sx = std::sin(x), sy = std::sin(y), sz = std::sin(z);
    Matrix m{cz*cy, cz*sx*sy-cx*sz, cz*cx*sy+sx*sz, get(5,6),
             sz*cy, sz*sx*sy+cx*cz, sz*cx*sy-sx*cz, get(6,7),
             -sy, cy*sx, cy*cx, get(7,8)};
    for (unsigned col = 0; col < 3; ++col) {
      float scale = get(8+col, 3+col);
      for (unsigned row = 0; row < 3; ++row) m[4*row+col] *= scale;
    }
    return m;
  }
};

inline Matrix concat(const Matrix& a, const Matrix& b) {
  Matrix m{};
  for (unsigned i = 0; i < 12; ++i) {
    unsigned row = i & ~3u, col = i & 3;
    m[i] = (col == 3 ? a[row+3] : 0) + a[row]*b[col] + a[row+1]*b[col+4] + a[row+2]*b[col+8];
  }
  return m;
}

struct Surface {
  unsigned joint, material, texture, animator;
  Curves color, uv;
};

inline bool event_id(const Archive& a, unsigned f, unsigned& event) {
  unsigned p;
  if (!a.bounds(f,20) || a.byte(f+12) != 40 || a.byte(f+13) || a.word(f+4) != 6 ||
      !a.pointer(f+16,&p) || !a.bounds(p,6) || a.byte(p) != 6 || a.byte(p+5)) return false;
  event = a.byte(p+1) | (a.byte(p+2)<<8) | (a.byte(p+3)<<16) | (unsigned(a.byte(p+4))<<24);
  return true;
}

struct Pose {
  const Archive& a;
  std::vector<Joint> joints;
  std::map<unsigned, Surface> surfaces;
  unsigned ticks = 1, period = 0, budget = 65536;
  bool animated = false;
  unsigned shared = none;

  explicit Pose(const Archive& file) : a(file) {}

  bool curves(unsigned field, Curves& out, unsigned channels) {
    unsigned ao, f;
    if (!link(a, field, ao)) return false;
    if (ao == none) return true;
    if (!a.bounds(ao, 16) || !link(a, ao + 8, f)) return false;
    float length = number(a.word(ao + 4));
    if (!(length >= 0 && length < 256) || length != int(length)) return false;
    bool loop = (a.word(ao) & (1u << 29)) && length;
    unsigned end = unsigned(length);
    std::set<unsigned> seen;
    while (f != none) {
      unsigned p;
      if (!a.bounds(f, 20) || !a.pointer(f+16, &p) || !seen.insert(f).second || seen.size() > 32) return false;
      unsigned size = a.word(f+4), type = a.byte(f+12);
      float start = number(a.word(f+8));
      if (!size || size > 4096 || size > budget || !a.bounds(p, size) ||
          !(start >= -1024 && start <= 1024)) return false;
      budget -= size;
      // Event channels (particles, sound and callbacks) have no evaluator.
      unsigned event;
      if (channels == 12 && type == 40 && event_id(a, f, event) && !(event & 63))
        shared = event >> 6;
      if (type && type <= channels) {
        Track t{type, end, loop, int(start), {}};
        Bytes bytes(size);
        for (unsigned k = 0; k < size; ++k) bytes[k] = a.byte(p+k);
        if (!t.decode(bytes.data(), size, a.byte(f+13), a.byte(f+14))) return false;
        if (loop && period && period != end) return false;
        if (loop) period = end;
        ticks = std::max(ticks, end + !loop);
        out.tracks.push_back(std::move(t));
        animated = true;
      }
      if (!link(a, f, f)) return false;
    }
    return true;
  }

  bool walk(unsigned j, unsigned anim, unsigned mat, unsigned parent, unsigned depth) {
    if (depth > 32) return false;
    while (j != none) {
      unsigned child, draw, sub = none, paint = none, material = none;
      if (!a.bounds(j, 64) || joints.size() >= 128 || !link(a, j+8, child) ||
          !link(a, j+16, draw)) return false;
      unsigned index = unsigned(joints.size());
      Joint node{parent, a.word(j+4), j, {}, {}};
      if (node.flags & 0x03e25020) return false;
      for (unsigned k = 0; k < 9; ++k) {
        const auto v = number(a.word(j+20+4*k));
        if (!(v >= -1024 && v <= 1024)) return false;
        // The spawner sets the live root's scale and position. Authored
        // animation still overrides the corresponding defaults.
        node.srt[k] = parent == none && k >= 3 ? float(k < 6) : v;
      }
      if (anim != none && (!a.bounds(anim, 12) || !link(a, anim, sub) ||
          !curves(anim+8, node.curves, 12) || !link(a, anim+4, anim))) return false;
      if (mat != none && (!a.bounds(mat, 12) || !link(a, mat, paint) || !link(a, mat+8, material) ||
          !link(a, mat+4, mat))) return false;
      joints.push_back(std::move(node));
      while (draw != none) {
        unsigned m, data, tex, next, ta = none;
        if (surfaces.size() >= 64 || !a.bounds(draw, 16) || !a.pointer(draw+8, &m) ||
            !a.bounds(m, 24) || !a.pointer(m+12, &data) || !a.bounds(data, 16) || !link(a, m+8, tex)) return false;
        if (tex != none && (!a.bounds(tex, 92) || !link(a, tex+4, next))) return false;
        // The last fully replacing image supplies color and alpha.
        if (tex != none && next != none && ((a.word(tex+64) & 0xff0000) == 0x230000 ||
            (a.bounds(next, 92) && a.word(next+8) && a.word(tex+64) == 0x30010))) {
          if (!a.bounds(next, 92)) return false;
          tex = next;
        }
        Surface s{index, m, tex, none, {}, {}};
        if (material != none && (!a.bounds(material, 16) || !curves(material+4, s.color, 13) ||
            !link(a, material+8, ta) || !link(a, material, material))) return false;
        for (unsigned i = 0; ta != none; ++i) {
          if (i >= 8 || !a.bounds(ta, 24)) return false;
          if (tex != none && a.word(ta+4) == a.word(tex+8)) {
            if (!curves(ta+8, s.uv, 24)) return false;
            s.animator = ta;
          }
          if (!link(a, ta, ta)) return false;
        }
        if (!surfaces.emplace(draw, std::move(s)).second || !link(a, draw+4, draw)) return false;
      }
      if (!walk(child, sub, paint, index, depth+1) || !link(a, j+12, j)) return false;
    }
    return anim == none && mat == none;
  }

  bool read(unsigned model) {
    unsigned j, anim, mat;
    return a.bounds(model, 20) && a.pointer(model+4, &j) && link(a, model+8, anim) && link(a, model+12, mat) &&
           walk(j, anim, mat, none, 0) && (!period || period == ticks);
  }

  // Each batch owns its local transform, visibility, texture mapping,
  // selected image and diffuse color. The game sees no source pointers.
  bool bake(unsigned draw, const std::vector<unsigned>& bones, Bytes& out, size_t header) const {
    const Surface& s = surfaces.at(draw);
    unsigned m = s.material, tex = s.texture, data = a.word(m+12);
    unsigned flags = a.word(m+4), pe;
    if (!link(a, m+20, pe) || (pe != none && !a.bounds(pe, 12))) return false;
    const unsigned stride = mu_pose_stride(unsigned(bones.size()-1));
    if (out.size() + ticks * stride > limit) return false;
    out[header+10] = uint8_t(ticks-1);
    out[header+11] = 1 | (period ? 2 : 0) | (flags & 0x20000000 ? 4 : 0) |
                     (pe != none && a.byte(pe+6) == 1 ? 8 : 0);
    // Preserve the two independent blend factors. For example a flame
    // can add its full RGB even though its texture has zero alpha.
    if (pe != none) {
      if (a.byte(pe+4) != 1 || a.byte(pe+5) > 7 || a.byte(pe+6) > 7) return false;
      if (a.byte(pe+5) != 4 || a.byte(pe+6) != 1)
        out[header+16] = uint8_t(0x80 | a.byte(pe+5)<<3 | a.byte(pe+6));
    }
    if (tex != none) {
      unsigned u = a.word(tex+52), v = a.word(tex+56);
      if (u > 2 || v > 2) return false;
      out[header+12] = uint8_t(u | v<<2);
    }
    const unsigned mapping = tex == none ? 0 : (a.word(tex+64) >> 16) & 255;
    unsigned ramp = none;
    if (tex != none && (!link(a, tex+88, ramp) || (ramp != none && !a.bounds(ramp, 32)))) return false;
    if (ramp != none && a.word(ramp+28) && (a.word(ramp+8) != 0x8580080f ||
        a.word(ramp+12) != 0x07070704 || a.word(ramp+28) != 0xc0000077)) return false;
    Bytes poses;
    for (unsigned tick = 0; tick < ticks; ++tick) {
      auto matrix = [&](unsigned bone) {
        Matrix world = identity;
        for (unsigned j = bone; j != none; j = joints[j].parent)
          world = concat(joints[j].local(tick), world);
        return world;
      };
      // A branch key shows or hides the whole subtree, including nodes
      // initially flagged hidden. A nearer key overrides its ancestor.
      float visible = joints[s.joint].flags & 16 ? 0.f : 1.f;
      for (unsigned j = s.joint; j != none; j = joints[j].parent) {
        const auto& curves = joints[j].curves;
        float key = curves.get(12, tick, -1);
        if (j == s.joint) key = curves.get(11, tick, key);
        if (key >= 0) {
          visible = key;
          break;
        }
      }
      auto fixed = [&](float v) {
        if (!(v >= -4096 && v <= 4096)) return false;
        append(poses, unsigned(int(v * 65536)));
        return true;
      };
      for (float x : matrix(bones.front())) if (!fixed(x)) return false;
      float uv[6] = {1,0,0,0,1,0};
      if (tex != none) {
        const auto get = [&](unsigned type, unsigned offset) {
          return s.uv.get(type, tick, number(a.word(tex+offset)));
        };
        float angle = -get(8,24), x = get(2,40), y = get(3,44);
        float u = get(4,28), v = get(5,32);
        if (!(angle >= -4096 && angle <= 4096 && u >= -4096 && u <= 4096 && v >= -4096 && v <= 4096)) return false;
        u = u ? a.byte(tex+60) / u : 0;
        v = v ? a.byte(tex+61) / v : 0;
        if (a.word(tex+56) == 2 && v) y += 1 / v;
        uv[0] = u * std::cos(angle);
        uv[1] = -u * std::sin(angle);
        uv[2] = -uv[0]*x - uv[1]*y;
        uv[3] = v * std::sin(angle);
        uv[4] = v * std::cos(angle);
        uv[5] = -uv[3]*x - uv[4]*y;
      }
      for (float x : uv) if (!fixed(x)) return false;
      for (unsigned i = 0; i < 3; ++i) {
        float x = s.color.get(4+i, tick, a.byte(data+4+i)/255.f);
        poses.push_back((flags & 3) == 2 ? 255 : uint8_t(std::clamp(x, 0.f, 1.f)*255));
      }
      float alpha = 1 - s.color.get(10, tick, 1-number(a.word(data+12)));
      if (!(alpha >= -16 && alpha <= 16)) return false;
      poses.push_back(uint8_t(std::clamp(alpha, 0.f, 1.f)*255));
      float image = s.uv.get(1, tick, 0);
      if (!(image >= 0 && image < std::max(1, int(out[header+9])))) return false;
      poses.push_back(uint8_t(image));
      poses.push_back(visible > .5f);
      float blend = tex == none ? 0 : s.uv.get(9, tick, number(a.word(tex+68)));
      if (!(blend >= -16 && blend <= 16)) return false;
      poses.push_back(uint8_t(std::clamp(blend, 0.f, 1.f)*255));
      poses.push_back(mapping == 0x23);
      poses.push_back((joints[s.joint].flags & 0xe00) == 0x200);
      if (ramp != none && a.word(ramp+28)) {
        poses.push_back(1);
        for (unsigned i = 0; i < 8; ++i) {
          float x = s.uv.get(12+i, tick, a.byte(ramp+16+i)/255.f);
          poses.push_back(uint8_t(std::clamp(x, 0.f, 1.f)*255));
        }
      }
      poses.resize(tick*stride+MU_POSE_BYTES);
      for (size_t i = 1; i < bones.size(); ++i)
        for (float x : matrix(bones[i])) if (!fixed(x)) return false;
      poses.resize((tick+1)*stride);
    }
    out.insert(out.begin()+header+32, poses.begin(), poses.end());
    return true;
  }
};

struct Attribute {
  unsigned id, mode, format, shift, stride, width, base;
};

struct Compiler {
  const Archive& a;
  const Bytes& file;
  unsigned remaining = 32768, batches = 128, pixels = 4194304;
  // Articles such as pills and turnips hold a chosen variant for the
  // lifetime of the item. The game provides that choice, never the table.
  const Pose* article = nullptr;
  unsigned image_table = none, image_count = 0;
  bool animation(unsigned track) {
    image_count = 0;
    if (!a.bounds(track, 24) || !link(a, track + 12, image_table)) return false;
    if (image_table == none) return true;
    const unsigned n = a.word(track + 20) >> 16;
    if (!n || n > 8 || !a.bounds(image_table, 4 * n)) return false;
    image_count = n;
    return true;
  }
  unsigned half(unsigned at) const { return a.byte(at) * 256 + a.byte(at + 1); }

  bool attributes(unsigned at, std::vector<Attribute>& layout) const {
    bool pos = false;
    for (; layout.size() < 16 && a.bounds(at, 24); at += 24) {
      const unsigned id = a.word(at), mode = a.word(at + 4), type = a.word(at + 12);
      if (id == 255) return pos;
      if ((!layout.empty() && id <= layout.back().id) || (id && id < 9) || id > 20 ||
          !mode || mode > 3 || type > 5 || a.byte(at + 16) > 30) return false;
      const unsigned count = a.word(at + 8);
      if (count > 1 || (id == 9 && !count) || (id == 10 && count) || (id >= 13 && !count)) return false;
      const bool color = id == 11 || id == 12;
      if ((!color && type > 4) || (!id && mode != 1)) return false;
      constexpr unsigned colors[] = {2, 3, 4, 2, 3, 4};
      const unsigned width = !id ? 1 : color ? colors[type] :
          (id >= 13 ? 2 : 3) * (type < 2 ? 1 : type < 4 ? 2 : 4);
      unsigned base = 0, stride = half(at + 18);
      if (mode != 1 && (stride < width || !a.pointer(at + 20, &base))) return false;
      layout.push_back({id, mode, type, a.byte(at + 16), stride, width, base});
      pos |= id == 9;
    }
    return false;
  }

  bool coordinate(const Attribute& v, unsigned at, unsigned count, uint8_t* out) const {
    for (unsigned i = 0; i < count; ++i) {
      float x;
      if (v.format == 4) {
        const unsigned bits = a.word(at);
        std::memcpy(&x, &bits, 4);
        at += 4;
      } else {
        int value = v.format < 2 ? a.byte(at) : half(at);
        if (v.format == 1) value = int8_t(value);
        if (v.format == 3) value = int16_t(value);
        x = float(value) / (1u << v.shift);
        at += v.format < 2 ? 1 : 2;
      }
      x *= count == 3 ? 32.f : 1024.f;
      if (!(x >= -32768 && x <= 32767)) return false;
      const uint16_t q = uint16_t(int(x));
      *out++ = uint8_t(q >> 8);
      *out++ = uint8_t(q);
    }
    return true;
  }

  bool vertex(const std::vector<Attribute>& layout, unsigned& at, unsigned end, unsigned color, unsigned normal,
              bool overlay, Bytes& out) const {
    const auto start = out.size();
    out.resize(start + 16);
    put(out, start + 12, color);
    for (const auto& v : layout) {
      const unsigned bytes = v.mode == 1 ? v.width : v.mode - 1;
      if (bytes > end - at) return false;
      uint64_t p = at;
      if (v.mode != 1) p = v.base + uint64_t(v.stride) * (bytes == 1 ? a.byte(at) : half(at));
      at += bytes;
      if (!a.bounds(p, v.width)) return false;
      if (!v.id) {
        if (a.byte(p) > 27 || a.byte(p) % 3) return false;
        out[start + 10] = a.byte(p);
      }
      if (v.id == 9 && !coordinate(v, unsigned(p), 3, out.data() + start)) return false;
      if (v.id == 13 && !coordinate(v, unsigned(p), 2, out.data() + start + 6)) return false;
      if (overlay && v.id == 14 && !coordinate(v, unsigned(p), 2, out.data()+start+12)) return false;
      if (normal && v.id == 10) {
        // GX normal arrays use a fixed binary point, unlike positions.
        for (unsigned i = 0; i < 3; ++i) {
          float n = v.format == 1 ? int8_t(a.byte(p+i)) / 64.f :
                    v.format == 3 ? int16_t(half(unsigned(p)+i*2)) / 16384.f :
                    v.format == 4 ? number(a.word(p+i*4)) : 2.f;
          if (!(n >= -2.f && n <= 2.f)) return false;
          out[start+normal+i] = uint8_t(int(std::clamp(n, -1.f, 1.f)*127));
        }
      }
      if (v.id == 11) {
        constexpr unsigned bits[][4] = {{5,6,5,0},{8,8,8,0},{8,8,8,0},{4,4,4,4},{6,6,6,6},{8,8,8,8}};
        unsigned raw = 0, shift = 8 * v.width;
        for (unsigned i = 0; i < v.width; ++i) raw = raw * 256 + a.byte(p + i);
        for (unsigned i = 0; i < 4; ++i) {
          const unsigned n = bits[v.format][i], mask = (1u << n) - 1;
          shift -= n;
          out[start + 12 + i] = mask ? uint8_t(((raw >> shift) & mask) * 255 / mask) : 255;
        }
      }
    }
    return true;
  }

  bool image(unsigned tex, unsigned image, Bytes& out, size_t header) {
    unsigned data;
    if (!a.bounds(image, 24) || !a.pointer(image, &data)) return false;
    const unsigned w = half(image + 4), h = half(image + 6), format = a.word(image + 8);
    const auto n = data_safety::gx_image_bytes(format, w, h);
    if (!n || !w || !h || w > 1024 || h > 1024 || !a.bounds(data, n) || w * h > pixels) return false;
    pixels -= w * h;
    const uint8_t* palette = nullptr;
    unsigned pf = 0;
    if (const auto len = data_safety::gx_palette_bytes(format)) {
      unsigned pal, colors;
      if (!a.pointer(uint64_t(tex) + 80, &pal) || !a.bounds(pal, 14) || !a.pointer(pal, &colors) ||
          a.word(pal + 4) > 2) return false;
      unsigned used = half(pal + 12) * 2;
      // GX loads complete 16-entry TLUT blocks. Accept a rounded tail
      // only when those bytes are present immediately before the image.
      if (used && uint64_t(colors) + ((used + 31) & ~31u) == data) used = data - colors;
      if (!used || used > len || !a.bounds(colors, used)) return false;
      palette = file.data() + 32 + colors;
      // Retail C8 maps can have fewer than 256 entries. Require all
      // indices to be present, including those in the final padded tile.
      if (used < len) {
        for (unsigned i = 0; i < n; ++i) {
          const unsigned v = a.byte(data + i);
          if (format == 8 ? (v >> 4) >= used / 2 || (v & 15) >= used / 2 :
              format == 9 ? v >= used / 2 : !(i & 1) && (half(data + i) & 0x3fff) >= used / 2) return false;
        }
      }
      pf = a.word(pal + 4);
    }
    unsigned side = 4;
    while (side < 128 && (side < w || side < h)) side *= 2;
    Bytes rgba;
    gx::decode_texture(file.data() + 32 + data, w, h, format, palette, pf, rgba);
    const auto tiled = gx_rgba8(box_resize(rgba.data(), w, h, side, side), side, side);
    if (out.size() + tiled.size() > limit || (out.size() > header + 32 && mu_mesh_word(out.data() + header) != side))
      return false;
    put(out, header, side);
    out.insert(out.end(), tiled.begin(), tiled.end());
    return true;
  }

  bool material(unsigned tex, Bytes& out, size_t header) {
    unsigned first;
    if (!a.pointer(uint64_t(tex) + 76, &first)) return false;
    return image(tex, first, out, header);
  }

  bool compile(unsigned draw, Bytes& out, const Pose* rig = nullptr) {
    unsigned m, mat, tex, p;
    if (!a.pointer(draw + 8, &m) || !a.bounds(m, 16) || !a.pointer(m + 12, &mat) ||
        !a.bounds(mat, 16) || !link(a, m + 8, tex) || !link(a, draw + 12, p)) return false;
    unsigned color = rig ? 0xffffffffu : a.word(mat + 4);
    const unsigned original = tex;
    if (!rig && (a.word(m+4) & 0x40000000)) {
      float alpha = number(a.word(mat+12));
      if (!(alpha >= 0 && alpha <= 1)) return false;
      color = (color & ~255u) | unsigned(255 * alpha);
    }
    bool second_uv = false;
    const Pose* source = rig ? rig : article;
    const Surface* selection = nullptr;
    if (source) {
      const auto& surface = source->surfaces.at(draw);
      if (rig) {
        // The joint can omit a draw pass even when its material exists.
        // Respect those authored masks on a combined root draw.
        const unsigned passes = (rig->joints[surface.joint].flags >> 18) & 7;
        const unsigned blend = (a.word(m+4) >> 29) & 3;
        if (blend == 1) return false;
        if (passes && !(passes & (blend == 0 ? 1 : blend == 2 ? 4 : 2))) return true;
      }
      if (surface.animator != none && !animation(surface.animator)) return false;
      if (surface.animator == none) image_count = 0;
      if (image_count) selection = &surface;
      if (rig || selection) {
        second_uv = tex != surface.texture;
        tex = surface.texture;
      }
    }
    while (p != none) {
      unsigned v, at;
      if (!batches || !a.bounds(p, 24) || !a.pointer(p + 8, &v) || !a.pointer(p + 16, &at)) return false;
      --batches;
      const unsigned size = half(p + 14) * 32;
      if (!size || size > limit || !a.bounds(at, size)) return false;
      std::vector<Attribute> layout;
      if (!attributes(v, layout)) return false;
      const size_t header = out.size();
      out.resize(header + 32);
      out[header + 8] = layout.front().id == 0;
      const bool lit = !rig && !selection && layout.front().id == 9 && layout.size() >= 2 &&
          layout[1].id == 10 && (a.word(m+4) & 7) == 4 &&
          (layout.size() == 2 || layout[2].id > 12);
      bool reflection = rig && tex != none && (a.word(tex+64)&15) == 1;
      if (reflection && layout.size() >= 2 && layout[1].id == 10 && layout.back().id <= 12) {
        out[header+15] = 2;
      } else if (reflection && !(a.word(m+4) & 0xff0)) {
        // An unused environment map can remain on a vertex-color batch.
        tex = none;
        reflection = false;
      } else if (reflection) return false;
      if (lit) {
        out[header+15] = 1;
        put(out, header+16, a.word(mat));
        put(out, header+20, color);
      }
      std::vector<unsigned> bones;
      if (rig) {
        unsigned owner = rig->surfaces.at(draw).joint;
        if (half(p+12) & 0x3000) {
          // At a skeleton root each unit-weight envelope uses its own
          // joint directly. Reject mixed weights and foreign joints.
          unsigned table, weight, j, end;
          if ((half(p+12) & 0x3000) != 0x2000 || !(rig->joints[owner].flags & 2) ||
              !a.pointer(p+20, &table) || !a.pointer(table, &weight)) return false;
          do {
            if (bones.size() == 10 || !a.bounds(weight, 12) || !a.pointer(weight, &j) ||
                a.word(weight+4) != 0x3f800000 || !link(a, weight+8, end) || end != none) return false;
            unsigned bone = 0;
            while (bone < rig->joints.size() && rig->joints[bone].offset != j) ++bone;
            if (bone == rig->joints.size()) return false;
            bones.push_back(bone);
            table += 4;
            if (!link(a, table, weight)) return false;
          } while (weight != none);
        } else bones.push_back(owner);
        out[header+8] = uint8_t(bones.size()-1);
      }
      bool overlay = !rig && selection && second_uv;
      if (selection) {
        if (!rig) {
          out[header+14] = second_uv ? 2 : 1;
          for (unsigned n = 0; n < 16; ++n) {
            float index = selection->uv.get(1, n, 0);
            if (!(index >= 0 && index < image_count)) return false;
            out[header+16+n] = uint8_t(index);
          }
        }
        out[header+9] = uint8_t(image_count);
        for (unsigned i = 0, frame; i < image_count; ++i)
          if (!a.pointer(image_table + 4*i, &frame) || !image(tex, frame, out, header)) return false;
        if (overlay) {
          // A face and its background may have different dimensions and
          // UV sets. Keep both, and select the face at draw time.
          unsigned op = a.word(tex+64);
          if (op != 0x180010 && op != 0x340010) return false;
          Bytes base(32);
          if (!material(original, base, 0) || out.size()+base.size()-32 > limit) return false;
          out[header+14] = op == 0x180010 ? 3 : 4;
          out[header+12] = uint8_t(mu_mesh_word(base.data()));
          out.insert(out.end(), base.begin()+32, base.end());
        }
      } else if (tex != none && !material(tex, out, header)) return false;
      if (second_uv) {
        // The animated layer uses its own UV set, with the retail scroll
        // and scale applied at draw time.
        if (layout.back().id < 14) return false;
        for (auto& attr : layout) {
          if (overlay && attr.id == 11) return false;
          if (attr.id == 13) attr.id = 14;
          else if (attr.id == 14) attr.id = 13;
        }
      }
      const auto start = out.size();
      const unsigned end = at + size;
      // Some exporters emit a GXBegin per triangle. Collapse each material
      // to one triangle list, keeping winding and the per-model vertex cap.
      append(out, 0);
      unsigned vertices = 0;
      while (at < end && a.byte(at)) {
        if (end - at < 3) return false;
        unsigned type = a.byte(at), n = half(at + 1);
        if (n < 3 || (type != 0x90 && type != 0x98 && type != 0xa0 && type != 0x80) ||
            (type == 0x90 && n % 3) || (type == 0x80 && n % 4)) return false;
        const unsigned count = type == 0x90 ? n : type == 0x80 ? n / 4 * 6 : 3 * (n - 2);
        if (count > remaining || out.size() + 16 * count > limit) return false;
        vertices += count;
        remaining -= count;
        at += 3;
        Bytes points;
        points.reserve(16 * n);
        for (unsigned i = 0; i < n; ++i)
          if (!vertex(layout, at, end, color, lit ? 12 : reflection ? 6 : 0, overlay, points)) return false;
        for (unsigned i = 0; i < count; ++i) {
          unsigned index = i, tri = i / 3, corner = i % 3;
          if (type == 0x80) {
            constexpr unsigned quad[] = {0, 1, 2, 0, 2, 3};
            index = 4 * (i / 6) + quad[i % 6];
          } else if (type == 0x98) index = tri + (corner < 2 ? corner ^ (tri & 1) : 2);
          else if (type == 0xa0) index = corner ? tri + corner : 0;
          const auto point = points.begin() + 16 * index;
          if (rig && point[10] >= 3 * bones.size()) return false;
          out.insert(out.end(), point, point + 16);
        }
      }
      while (at < end) if (a.byte(at++)) return false;
      put(out, start, 0x900000 | vertices);
      put(out, header + 4, unsigned(out.size() - start));
      out.resize((out.size() + 31) & ~size_t(31));
      out[header+13] = uint8_t(half(p+12)>>14);
      if (rig && !rig->bake(draw, bones, out, header)) return false;
      if (!link(a, p + 4, p)) return false;
    }
    return true;
  }
};
// A root event can name a shared visual burst instead of the fighter's
// particle bank. Recognize a flat group of emitters in the pinned disc
// archive. Bake their pictures as camera-facing triangles. Never start a
// generator, invoke an event, advance gameplay RNG or run an opcode stream.
inline bool burst(const Bytes& common, unsigned id, unsigned period, Bytes& out) {
  Archive a(common);
  unsigned root, bank, textures;
  if (!period || period > 32 || !a.parse() || !a.root("effCommonDataTable", &root) ||
      !a.pointer(root, &bank) || !a.pointer(root+4, &textures) || !a.bounds(bank, 12) ||
      !a.bounds(textures, 4)) return false;
  auto emitter = [&](unsigned i, unsigned& at) {
    if (i >= a.word(bank+8) || !a.bounds(bank+12+4*i, 4)) return false;
    uint64_t p = uint64_t(bank) + a.word(bank+12+4*i);
    if (!a.bounds(p, 76)) return false;
    at = unsigned(p);
    return true;
  };
  unsigned group;
  if (!emitter(id, group) || a.byte(group+72) != 255) return false;
  struct Layer { unsigned cell, count, life; float speed, radius, size, rate; bool smoke; };
  std::vector<Layer> layers;
  Bytes atlas(128*128*4);
  unsigned cell = 0;
  for (unsigned j = group+60; j < group+72; j += 4) {
    unsigned e;
    if (a.byte(j) != 0xef || a.byte(j+3) != 3 || !emitter((a.word(j)>>8)&65535, e)) return false;
    unsigned index = a.word(e) & 65535;
    if (index >= a.word(textures) || !a.bounds(textures+4+4*index, 4)) return false;
    uint64_t t = uint64_t(textures) + a.word(textures+4+4*index);
    if (!a.bounds(t, 24)) return false;
    unsigned n = a.word(t), fmt = a.word(t+4), side = a.word(t+12);
    if (n != 6 || fmt > 3 || side != a.word(t+16) || (side != 32 && side != 64) ||
        !a.bounds(t+24, 4*n)) return false;
    unsigned count = fmt == 3 ? 3 : 4, first = fmt == 3 ? 3 : 0;
    Layer layer{cell, count, a.word(e+4)&65535, number(a.word(e+24)), number(a.word(e+32)),
                number(a.word(e+44)), -number(a.word(e+40)), fmt == 0};
    if (!layer.life || layer.life > 24 || !(layer.speed > 0 && layer.speed <= 8) ||
        !(layer.rate > 0 && layer.rate <= 1 && layer.size > 0 && layer.size <= 8 &&
          layer.radius >= 0 && layer.radius <= 16)) return false;
    layers.push_back(layer);
    for (unsigned k = 0; k < count; ++k, ++cell) {
      uint64_t offset = uint64_t(textures) + a.word(t+24+4*(first+k));
      if (!a.bounds(offset, data_safety::gx_image_bytes(fmt, side, side))) return false;
      Bytes image;
      gx::decode_texture(common.data()+32+offset, side, side, fmt, nullptr, 0, image);
      image = box_resize(image.data(), side, side, 32, 32);
      for (unsigned y = 0; y < 32; ++y)
        std::memcpy(atlas.data()+4*((32*(cell/4)+y)*128+32*(cell%4)), image.data()+y*128, 128);
    }
  }
  auto header = out.size();
  out.resize(header+32);
  put(out, header, 128);
  out[header+10] = uint8_t(2*period-1);
  out[header+11] = 23; // looping, no depth write, camera-facing
  out.resize(out.size()+2*period*MU_POSE_BYTES);
  auto texture = gx_rgba8(atlas, 128, 128);
  out.insert(out.end(), texture.begin(), texture.end());
  auto start = out.size();
  append(out, 0);
  unsigned vertices = 0;
  for (unsigned tick = 0; tick < 2*period; ++tick) {
    size_t pose = header+32+MU_POSE_BYTES*tick;
    unsigned begin = vertices;
    for (auto& l : layers) {
      // Deterministic radial sampling. A launch has no previous cycle
      // of smoke. Age is measured in ticks of the parent animation.
      for (unsigned birth = 1; birth <= tick; ++birth) {
        unsigned age = tick - birth;
        if (age >= l.life || int(birth*l.rate) == int((birth-1)*l.rate)) continue;
        float t = float(age)/l.life;
        float x = l.radius * std::sin(birth*2.4f+l.cell);
        float y = (age+1)*l.speed*(l.smoke ? 1.f : .83f);
        float half = l.smoke ? l.size*(.5f+.72f*t) : 4.2f+1.8f*t;
        unsigned tile = l.cell + std::min(l.count-1, unsigned(t*l.count));
        unsigned opacity = unsigned((l.smoke ? 145 : 255) * std::min(1.f, 3*(1-t)));
        unsigned color = l.smoke ? 0x99999900 : t < .33f ? 0xffffcd00 : t < .55f ? 0xff984c00 : 0xff382000;
        for (unsigned corner : {0u,1u,2u,0u,2u,3u}) {
          bool right = corner == 1 || corner == 2, top = corner >= 2;
          unsigned u = 256*(tile%4)+(right ? 252 : 4), v = 256*(tile/4)+(top ? 4 : 252);
          unsigned px = uint16_t(int(32*(x + (right ? half : -half))));
          unsigned py = uint16_t(int(32*(y + (top ? half : -half))));
          append(out, (px << 16) | py);
          append(out, u);
          append(out, v << 16);
          append(out, color | opacity);
          ++vertices;
        }
      }
    }
    out[pose+77] = vertices != begin;
    put(out, pose+80, begin);
    put(out, pose+84, vertices-begin);
  }
  put(out, start, 0x900000 | vertices);
  put(out, header+4, unsigned(out.size()-start));
  out.resize((out.size()+31)&~size_t(31));
  return vertices && out.size() <= limit;
}

}  // namespace host::cosmetics::effect_mesh
