// The structure check of costumes, stages, and composed menu scenes: data the game's
// loaders and the renderer follow is read here first, through one bounded reader, and the file is
// accepted only when every offset, count, size, index and format lies inside the file and inside the
// limits the loaders assume. What the check does not know is a refusal, not a pass.
//
// The game side this mirrors (sourceport/extern/melee, sysdolphin/baselib): archive.c (the container,
// relocation and extern chains), jobj.c JObjLoad (joint tree), dobj.c, mobj.c, tobj.c (texture objects,
// image and palette descriptors, texture animation tables), pobj.c (vertex descriptor lists, display
// lists, envelopes, shape sets), aobj.c and fobj.c (animation tracks), and for a stage gr/ground.c
// (map_head), mp/mplib.c (coll_data) and particle.c (map_ptcl, map_texg). The renderer
// (port/runtime/gx/gx_core.cpp) reads vertex arrays by the indices in a display list and runs any GX
// command a display list holds, so a display list here holds draw commands only and every index is
// checked against its array.
//
// A pointer field holds an address only when the relocation table lists it; a listed field whose
// value is 0 is the address of data offset 0, as the game's relocation makes it. A field that is not
// listed must be 0: the game would read any other value as an address outside the file.
//
// Every retail costume and stage file of NTSC 1.02 passes (port_model_check_corpus).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace host::model_check {

enum class Kind { Costume, Stage, MainMenu, CharacterSelect, StageSelect };

// The limits. Retail's largest value is beside each where one was measured (NTSC 1.02, every costume
// and stage file); the game's own bound is named where the limit is the game's.
struct Limits {
  static constexpr uint32_t kCostumeBytes = 16u << 20;       // mu_port_costume.c kMaxBytes
  static constexpr uint32_t kStageBytes = 64u << 20;         // the importer's cap (kMaxAssetBytes)
  static constexpr uint32_t kRoots = 1024;                   // dat_check.h, cosmetic rules
  static constexpr uint32_t kExterns = 1024;
  static constexpr uint32_t kCostumeJoints = 1024;           // cosmetic_checks.cpp same_tree; retail 118
  static constexpr uint32_t kStageJoints = 4096;             // mod_data_safety.h joint_tree_plain; retail 167
  static constexpr uint32_t kJointDepth = 128;               // retail 15; the loader recurses by depth
  static constexpr uint32_t kJointLinks = 1024;              // child and next links from a root to a joint; retail 101
  static constexpr uint32_t kDisplayObjects = 127;           // per fighter joint: ftparts.c stops at 128; retail 82
  static constexpr uint32_t kStageDisplayObjects = 512;      // per stage joint; retail 128
  static constexpr uint32_t kMeshes = 1024;                  // meshes per display object; retail 23, the owner's skins 420
  static constexpr uint32_t kTextures = 32;                  // textures per material; retail 5. The game gives the first 8
                                                             // a map and leaves the rest out (tobj.c HSD_TObjAssignResources)
  static constexpr uint32_t kVertexAttributes = 21;          // every GX attribute once
  static constexpr uint32_t kEnvelopes = 10;                 // pobj.c SetupEnvelopeModelMtx loads 10 matrices; retail 10
  static constexpr uint32_t kWeights = 32;                   // joints blended into one matrix; retail 18
  static constexpr uint32_t kImageSide = 1024;               // GX's largest texture
  static constexpr uint32_t kMipLevels = 11;                 // retail 10
  static constexpr uint32_t kPaletteEntries = 16384;         // retail 256
  static constexpr uint32_t kTracks = 64;                    // tracks per animation; retail 10
  static constexpr uint32_t kTrackBytes = 1u << 20;          // one track's key data
  static constexpr uint32_t kAnimationList = 256;            // a stage model's animation lists (stage_dat_safety.h); retail 22
  static constexpr uint32_t kTableEntries = 256;             // a texture animation's image or palette table; retail 25, skins 119
  static constexpr uint32_t kChain = 256;                    // texture animation, light and shape animation lists; retail 5
  static constexpr uint32_t kStageModels = 256;              // stage_dat_safety.h; retail 41
  static constexpr uint32_t kStagePoints = 261;              // gr/types.h StageInfo::x280
  static constexpr uint32_t kShapes = 256;                   // key shapes of a shape set
  static constexpr uint32_t kShapeVertices = 2000;           // pobj.c HSD_DEFAULT_MAX_SHAPE_VERTICES
  static constexpr uint32_t kShapeNormals = 2000;            // pobj.c HSD_DEFAULT_MAX_SHAPE_NORMALS
  static constexpr uint64_t kWork = 4u << 20;                // structures and display-list vertices read, in all; retail 154,306
};

struct Facts {
  uint32_t joints = 0, display_objects = 0, materials = 0, textures = 0, images = 0, palettes = 0;
  uint32_t meshes = 0, display_lists = 0, vertices = 0, envelopes = 0, shape_sets = 0;
  uint32_t animations = 0, tracks = 0, externs = 0;
  uint64_t display_list_bytes = 0, image_bytes = 0;
};

struct Verdict {
  bool ok = false;
  std::string reason;                       // why not; empty when ok
  Facts facts;
  std::map<std::string, uint64_t> census;   // only when asked for: what was met, largest value per key
};

// Never throws, never reads outside [bytes, bytes + size). `census`: also fill Verdict::census (the
// corpus tool sizes the limits from it).
Verdict check(Kind kind, const uint8_t* bytes, size_t size, bool census = false);
inline Verdict check(Kind kind, const std::vector<uint8_t>& bytes) { return check(kind, bytes.data(), bytes.size()); }

// The same verdict, worked out once per file content: kept by kind and SHA-256 of the bytes (the
// last few hundred files). The costume and stage paths that hand a file to the game ask this.
// `why` (may be null) gets the reason of a refusal.
bool usable(Kind kind, const std::vector<uint8_t>& bytes, std::string* why = nullptr);
// How many files `usable` has checked in full and how many it answered from memory (tests, logs).
void usable_counts(uint64_t* checked, uint64_t* remembered);

// A runtime copy for an otherwise valid costume with oversized textures. Empty if no
// conversion is possible or needed. The caller still checks the costume against retail.
std::vector<uint8_t> fit_costume_textures(const std::vector<uint8_t>& bytes, const std::string& refusal);

struct DrawRange {
  uint32_t at, size;
  uint8_t mask;
  enum Kind { Color, Texture, Model } kind;
  uint32_t track_keys = UINT32_MAX;
  enum Value { Untyped, Rgba, JointPass, MaterialBlend, Vertex, KeyValue, ParticleColor, TevRgba } value = Untyped;
  uint32_t source = 0, source_size = 0;
  uint8_t format = 0;
  uint8_t channel = 0;
};

// Byte ranges reached by the renderer from a retail-layout model. The caller
// must keep the archive's topology and permit only ranges present on both sides.
Verdict effect_draw_ranges(const std::vector<uint8_t>& bytes, uint32_t joint, uint32_t anim,
                           uint32_t material_anim, bool article, std::vector<DrawRange>* ranges,
                           bool typed = false);

}  // namespace host::model_check
