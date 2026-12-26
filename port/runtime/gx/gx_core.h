// GX command processor: decodes the FIFO stream into register state and captured frames.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <functional>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <array>
#include <memory>
#include <string>
#include <new>
#include <vector>
#include "gx_regs.h"
#include "prewarm.h"
#include "native_draw_audit.h"
#include "../abi/mu_native_pose.h"
#include "../host/tick_timing.h"
#include "rtx_semantics.h"
#include "texture_snapshot.h"

struct MuNativePoseSnapshot;

namespace gx {

constexpr int EFB_WIDTH = 640, EFB_HEIGHT = 528;

#pragma pack(push, 1)
struct Vertex {
  float pos[3];
  float nrm[3];
  uint8_t col0[4];
  uint8_t col1[4];
  float uv[8][2];
  uint8_t posmtx;
  uint8_t texmtx[8];
  uint8_t pad[3];
};
#pragma pack(pop)
static_assert(sizeof(Vertex) == 108, "vertex layout");

// Components present in the vertex stream (VB_HAS_* in Dolphin).
enum : uint32_t {
  VB_HAS_POSMTXIDX = 1u << 0,
  VB_HAS_TEXMTXIDX0 = 1u << 1,   // ..7 -> bits 1..8
  VB_HAS_NRM0 = 1u << 10, VB_HAS_NRM1 = 1u << 11, VB_HAS_NRM2 = 1u << 12,
  VB_HAS_COL0 = 1u << 13, VB_HAS_COL1 = 1u << 14,
  VB_HAS_UV0 = 1u << 15,         // ..7 -> bits 15..22
};

// Snapshot of everything a draw needs; the backend replays these.
struct TextureRef {
  uint32_t addr = 0, width = 0, height = 0, format = 0, tlut_addr = 0, tlut_format = 0;
  uint32_t mode0 = 0, mode1 = 0;   // wrap/filter/lod
  uint32_t mip_levels = 1;
  std::shared_ptr<const TextureSnapshot> data;
  bool used = false;
};

struct AuthoredPose;
struct NativePoseBridgeStats {
  uint64_t snapshots = 0;
  uint64_t rigid_captured = 0;
  uint64_t envelope_scopes = 0;
  uint64_t envelope_captured = 0;
  // Captures split by the PObj class's setup_mtx: the stock HSD path (the population the Legacy
  // observer hooks) versus a custom one (fighters' ftParts path, which Legacy never observes).
  uint64_t captured_default_setup = 0;
  uint64_t captured_custom_setup = 0;
  uint64_t invalid_payloads = 0;
  uint64_t rejected[MU_NATIVE_POSE_REJECT_COUNT]{};
};
struct DrawSegment {
  uint32_t first_vertex, vertex_count;
  uint32_t primitive;
};

enum class DrawTopology { Unsupported, Triangles, Lines };

// Appends one GX primitive's indices while preserving the boundary between adjacent commands.
// In particular, two strips must never grow a triangle across their shared batch boundary.
inline DrawTopology append_segment_indices(std::vector<uint32_t>& out, uint32_t primitive,
                                           uint32_t count, uint32_t base) {
  switch (primitive) {
    case 0x80: case 0x88:
      for (uint32_t i = 0; i + 3 < count; i += 4)
        out.insert(out.end(), {base+i, base+i+1, base+i+2, base+i, base+i+2, base+i+3});
      return DrawTopology::Triangles;
    case 0x90:
      for (uint32_t i = 0; i + 2 < count; i += 3)
        out.insert(out.end(), {base+i, base+i+1, base+i+2});
      return DrawTopology::Triangles;
    case 0x98:
      for (uint32_t i = 2; i < count; ++i) {
        if (i & 1) out.insert(out.end(), {base+i-1, base+i-2, base+i});
        else out.insert(out.end(), {base+i-2, base+i-1, base+i});
      }
      return DrawTopology::Triangles;
    case 0xA0:
      for (uint32_t i = 2; i < count; ++i)
        out.insert(out.end(), {base, base+i-1, base+i});
      return DrawTopology::Triangles;
    case 0xA8:
      for (uint32_t i = 0; i + 1 < count; i += 2)
        out.insert(out.end(), {base+i, base+i+1});
      return DrawTopology::Lines;
    case 0xB0:
      for (uint32_t i = 1; i < count; ++i)
        out.insert(out.end(), {base+i-1, base+i});
      return DrawTopology::Lines;
    default:
      return DrawTopology::Unsupported;
  }
}
struct DrawCall {
  // ~5 KB of register and matrix snapshots, recorded ~1400 times per simulation frame. Zeroing all
  // of that costs real time on the simulation thread, so record_draw (which overwrites every one of
  // those arrays) opts out with the tag below. Every other caller gets the safe zeroed default.
  struct SkipInit {};
  DrawCall() = default;
  explicit DrawCall(SkipInit) {}
  uint32_t primitive;              // GX primitive opcode & 0xF8
  uint32_t first_vertex, vertex_count;
  // Consecutive primitive commands in one display list share all render state. They are retained as
  // separate index ranges inside one backend draw instead of duplicating a 5 KB DrawCall for each.
  uint32_t first_segment = 0, segment_count = 0;
  uint32_t components;
  // Register snapshots used by shader generation and pipeline state.
  BPMemory bp;
  // XF subset needed by the vertex shader (matrices are copied in full: simplest and rollback-safe).
  float posMatrices[256];
  float normalMatrices[96];
  float postMatrices[256];
  uint8_t lights[8][64];           // raw light blocks (Light struct is 64 bytes)
  uint32_t xf_regs[0x58];          // 0x1000..0x1057
  uint32_t matrix_index_a, matrix_index_b;
  int32_t tev_colors[4][4];   // RGBA, signed 11-bit (BP E0-E7 writes with type 0)
  int32_t tev_kcolors[4][4];  // RGBA (type 1 writes)
  TextureRef textures[8] = {};     // snapshot_textures relies on `used` starting false
  int viewport_x = 0, viewport_y = 0, viewport_w = 0, viewport_h = 0;  // unused placeholders (computed by backend)
  // Stable identity of this draw across frames (display-list address + call ordinal + draw ordinal,
  // or texture/size/ordinal for immediate-mode draws). Used to pair draws for sub-frame rendering.
  uint64_t identity = 0;
  std::shared_ptr<const AuthoredPose> authored_pose;
  uint64_t object_generation = 0; // Allocated JObj lifetime; zero means unobserved.
  // Player slot (0..5) whose fighter rendered this draw, 0xFC..0xFE for items and effects,
  // 0xFF for everything else. Display only: it feeds the per-player tint, sub-frame prediction
  // and Arcade backdrop filtering, is not part of `identity` and never reaches a shader UID.
  uint8_t owner_player = 0xFF;
  uint32_t fighter_tint = 0;  // local color overlay captured with this draw
  // The stage map gobj a draw came from (Source Port token 0xF7): its index (0..0x3F), 0x80 set when
  // the game calls it scenery, 0x40 when its props stand close behind the floor (abi/mu_stage_scenery.h);
  // 0xFF for anything else or unknown. Display only.
  uint8_t stage_map = 0xFF;
  // Skinned (envelope) draw: the fighter's model. Its shadow and its effects are rigid draws, so
  // this is what tells the model apart from everything else the same player renders.
  bool skinned = false;
  // A camera-space quad whose corners sit exactly on the edges of its camera's frustum: a stage's
  // backdrop plane authored to fill the view (for example, Poke Floats' sky gradient).
  bool frustum_backdrop = false;
  // Render semantics from the native game (tokens 0xF3-0xF6, rtx_semantics.h): indices into
  // Frame::rtx. Display only, like owner_player: not part of `identity`, never in a shader UID.
  RtxDrawInfo rtx;
  // Render-thread cache: the pipeline resolved for this draw (valid for the backend that set it).
  // Sub-frames re-present the same draws, so the shader UIDs are hashed once per simulation frame.
  mutable void* cached_pipeline = nullptr;
  mutable uint64_t cached_pipeline_owner = 0;
};

// Replacement transform state for one draw when a sub-frame is rendered between simulation frames.
struct DrawMatrices {
  float pos[256];
  float nrm[96];
  // Effects that rewrite their vertex stream every simulation frame (sparks, shields, hit flashes)
  // cannot be moved by a matrix. When set, the renderer draws these vertices instead of the frame's.
  const Vertex* vertices = nullptr;
  // A smoothly changing game camera (pause/unpause zoom) belongs on the same
  // presentation timeline as its model-view matrices.
  float projection[6] = {};
  bool has_projection = false;
};

struct EfbCopy {
  uint32_t dest_addr, dest_stride, src_x, src_y, src_w, src_h;
  uint32_t format;   // copy format (tp_realFormat)
  bool to_xfb, clear, intensity, half_scale, is_depth;
  bool efb_alpha;     // the EFB pixel format keeps alpha (RGBA6_Z24); otherwise copies read alpha as 1, as on hardware
  uint32_t clear_color, clear_z;  // ARGB, 24-bit z
  float y_scale;
};

struct FrameCommand {
  enum Kind { Draw, Copy } kind;
  uint32_t index;   // into draws or copies
};

struct HudPlayerSnapshot {
  int damage = 0, stocks = 0;
  float tag_x = 0, tag_y = 0; // Melee's 640x480 screen coordinates
  bool present = false, tag_visible = false;
  // The Arcade look's combo counter: the player this one's combo link holds right after a hit (Fighter
  // x2094, -1 none), this player's percent, and whether it cannot act (hitlag, damage, down, grabbed).
  int combo_link = -1;
  float percent = 0;
  bool stunned = false;
  // The community codes' overlays: Nana's damage (-1 no Nana in play) and the team (-1 not teams).
  int nana_damage = -1, team = -1;
};

// The frame's vertex storage leaves new elements uninitialised on resize (Vertex is plain data):
// decode_run writes every byte of each vertex it decodes, on the decode worker, so the simulation
// thread no longer zeroes about 4 MB a frame with Animelee CE only for the worker to overwrite it.
// resize(n, Vertex{}) still zeroes where a caller wants that.
template <class T>
struct UninitAllocator : std::allocator<T> {
  template <class U> struct rebind { using other = UninitAllocator<U>; };
  UninitAllocator() noexcept = default;
  template <class U> UninitAllocator(const UninitAllocator<U>&) noexcept {}
  template <class U> void construct(U* p) noexcept { ::new ((void*)p) U; }
  template <class U, class... A> void construct(U* p, A&&... a) { ::new ((void*)p) U(std::forward<A>(a)...); }
};
using VertexVector = std::vector<Vertex, UninitAllocator<Vertex>>;

struct Frame {
  VertexVector vertices;
  std::vector<DrawSegment> segments;
  std::vector<DrawCall> draws;
  std::vector<EfbCopy> copies;
  std::vector<FrameCommand> commands;
  std::array<HudPlayerSnapshot, 4> hud_players{};
  std::shared_ptr<const std::array<std::string, 4>> player_names;
  uint64_t sequence = 0;
  uint32_t source_retrace = 0, source_match_frame = 0;
  int32_t source_replay_frame = INT32_MIN;
  // The game's scene controller when this frame was finished: major scene (2 VS, 0x1C training,
  // 1 the menus) and the minor scene within it (2 is in-game for the match modes; the character and
  // stage selects come before it). Read on the simulation thread; the presentation thread decides
  // from it whether there is a match on screen.
  uint8_t scene_major = 0, scene_minor = 0;
  float widescreen_aspect = 0.0f;   // aspect used by the game's draw camera, zero for the authored picture
  double time = 0.0;   // host seconds of the retrace this frame belongs to (see host::frame_time)
  host::TickTiming tick;   // latency trace: the tick that produced this frame (host::tick_timing)
  double replay_period = 0.0;  // Slow replay interval, in seconds. tick.target is its release time.
  // The game's timeline jumped between the previous frame and this one: an online rollback loaded
  // an older state and simulated forward again. The two frames are not neighbours in time, so
  // nothing may be blended between them (see mark_discontinuity).
  bool discontinuous = false;
  // The jump was not an online rollback (a Training Lab load, a replay seek, skipped frames): the
  // new state can be anywhere, so not even a fighter's pose may be carried across it.
  bool hard_cut = false;
  // Display latency test (set_latency_test): -1 the picture as drawn, 0 all black, 1 all white. Decided
  // from the pads the game read for this frame, so a photodiode times the same input-to-photon path.
  int8_t test_fill = -1;
  // Render semantics the native game sent with this frame's draws (empty unless rtx_semantics_enabled).
  RtxFrameSemantics rtx;
  // Reserve enough storage for an ordinary match before the first large scene is decoded. DrawCall
  // is about 5 KB, so a vector growth during a Stadium transformation can otherwise copy several
  // megabytes on the simulation thread and miss a 16.7 ms frame. Recycled frames retain this memory.
  void reserve_gameplay_capacity(size_t vertex_count = 65536, size_t draw_count = 1024,
                                 size_t segment_count = 2048, size_t command_count = 2048,
                                 size_t copy_count = 16) noexcept {
    // Headroom is optional. Under Windows commit pressure, a speculative reserve must
    // not terminate a frame that was already submitted successfully. Vector reserve
    // preserves existing storage on failure; real geometry can still use that capacity.
    try {
      vertices.reserve(vertex_count);
      draws.reserve(draw_count);
      segments.reserve(segment_count);
      commands.reserve(command_count);
      copies.reserve(copy_count);
    } catch (const std::bad_alloc&) {
      // Ordinary vector growth remains checked by its caller if actual geometry needs
      // more memory. Skipping this optimization does not omit any draw or game state.
    }
  }
  // sequence and time are reset too: a recycled frame is handed back to the producer as "cleared",
  // and the renderer decides when to present by comparing sequences. Leaving a stale one on a
  // buffer that is about to be refilled is only harmless while every producer remembers to assign
  // one before pushing.
  void clear() { vertices.clear(); segments.clear(); draws.clear(); copies.clear(); commands.clear(); hud_players = {}; player_names = {}; sequence = 0; source_retrace = source_match_frame = 0; source_replay_frame = INT32_MIN; widescreen_aspect = 0.0f; time = 0.0; tick = {}; discontinuous = false; hard_cut = false; test_fill = -1; rtx.clear(); }
};

// Display latency test for photodiode testers that press X + D-pad Down (LDAT, pico lag testers;
// the Lossless adapter's test is the separate lag test launch, shim/mu_lagtest.c): while on, X + D-pad Down on any controller turns the picture all black, then switches it
// between black and white with each press; X + D-pad Up gives the picture back. Visual only: the game
// never sees it, so it is the same online. presented_test_fill is the fill of the frame a backend is
// drawing now (set in submit_frame), read by the overlay that paints it.
void set_latency_test(bool on);
void set_presented_test_fill(int fill);
int presented_test_fill();

// The panel publishes visual-only HUD controls to the simulation thread.
void set_hud_scales(int stocks_percent, int damage_percent, bool pal_stocks);
// Native game HUD settings: stock and damage scales in bytes 0 and 1, hide percents at bit 16.
uint32_t hud_scales_packed();
void set_hide_percents(bool on);
// "Fountain of Dreams reflections" is read through MuHostApi.display_options at stage load.
void set_fod_reflections(bool on);
bool fod_reflections_active();
// "Character select background plays through" (RenderOptions::css_background_free), read by both engines.
void set_css_background_free(bool on);
bool css_background_free_active();
// "Always show player tags" (RenderOptions::player_tags_always), published the same way: the P1 / P2
// markers over the fighters stay up for the whole match. Display only, both engines.
void set_player_tags_always(bool on);
bool player_tags_always_active();
// "Shield colours" (VIDEO): the shield bubble and the KO blast of each in-game slot in a colour of the
// player's choosing (0 the port's own, else 0x1000000 | RGB). Offline each port's own setting; in an
// online match the player's "Online" colour on their own slot and, on an opponent's slot, the colour that
// opponent sent (Melee Unlocked players send it after connecting; Slippi Dolphin sends none, so their
// port colour stays). KO blasts in team matches keep the team colours. Display only. The presets offered beside the
// colour wheel are the game's own: the 18 shield colors in the shared palette.
constexpr int kShieldColorCount = 18;
extern const uint8_t kShieldColorRgb[kShieldColorCount][3];
extern const char* const kShieldColorNames[kShieldColorCount];
void set_shield_colors(const uint32_t ports[4], uint32_t online);
constexpr uint32_t kShieldPortColor = 0x2000000u;  // Online explicitly uses the port color instead of inheriting P1.
uint32_t shield_color_preference(int profile);
bool set_shield_color_preference(int profile, uint32_t color);
uint32_t shield_color_online();   // the player's own online colour, for the connect message
uint32_t shield_color(int slot);   // 0 the port's own, else 0x1000000 | RGB
// "Arcade look" bits (MU_DISPLAY_OPTION_HITBOXES and the next two, and the renderer's 2D camera), from
// the saved checkbox, the Practice menu's Tools rows, and a pasted always-display hitbox code. The
// native game reads their union each draw.
enum class ArcadeSource { Settings, Practice, Codes, Count };
// The same values as MU_DISPLAY_OPTION_HITBOXES and the next two (source_host_options.cpp asserts it); the
// game reads only these (and the grid). The host's own: the 2D camera and the combo counter.
constexpr uint32_t kArcadeHitboxes = 0x20u, kArcadeProjectileHitboxes = 0x40u, kArcadeHitboxesBehind = 0x80u,
                   kArcadeGrid = 0x100u;
constexpr uint32_t kArcadeGameBits = kArcadeHitboxes | kArcadeProjectileHitboxes | kArcadeHitboxesBehind | kArcadeGrid;
constexpr uint32_t kArcadeCamera2d = 0x10000u, kArcadeComboCounter = 0x20000u;
void set_arcade_display(ArcadeSource source, uint32_t bits);
// Without the hitboxes and the combo counter while clean_replay_active(): the look's own picture
// (its grid, its 2D camera) stays.
uint32_t arcade_display();
// "Clean replays" (Overlays) is on and a replay is playing: nothing of ours is drawn over the game.
bool clean_replay_active();
// The native game submits its HUD players once per drawn frame on the simulation thread.
void set_native_hud_player(int slot, bool present, int damage, int stocks, float tag_x, float tag_y,
                           bool tag_visible);
void set_native_hud_combo(int slot, int link, float percent, bool stunned);   // MuHostApi.hud_combo, simulation thread
// Since host API 31 (upstream's 24): Nana's damage and the player's team, for the community codes' overlays.
void set_native_hud_extras(int slot, int nana_damage, int team);
// Whether a frame certainly shows a running match. Anything else counts as a menu: the character and
// stage selects are minor scenes 0 and 1 of every mode that plays a match, the match is 2 and up.
inline bool frame_in_match(const Frame& f) {
  const uint8_t major = f.scene_major, minor = f.scene_minor;
  // Slippi online play is major scene 08: its character select is minor 0, the match minor 2, and
  // the screens around them (splash, results) other minors. Missing from the list below, an online
  // match used to be treated as a menu: sub-frame animation ran in its menu mode for whole matches.
  if (major == 0x08) return minor == 2;
  // Debug VS hosts replay playback: minor 1 is play and minor 3 is results.
  if (major == 0x0E) return minor == 1;
  // Event Match (including TM-CE) uses minor 0 for CSS, 1 for play and 2 for SSS.
  if (major == 0x2B) return minor == 1;
  // The 1P modes number their scenes their own way (the game's scene tables, gm/gmclassic.c,
  // gmadventure.c, gmallstar.c, gmmultiman.c, gmhomerun.c). With the "minor 2 and up" rule below,
  // the first fight of Classic (minor 1), Adventure (minor 1) and All-Star (minors 0 and 1) and the
  // only fight of the Stadium modes (minor 1) counted as a menu, and pausing there lost sub-frame
  // smoothing for the whole pause zoom, while their splash screens and cutscenes counted as matches.
  // Classic: 8 * stage + 1 is a fight, 8 * stage its splash, 0x68 and up the endings and the CSS.
  if (major == 0x03) return minor < 0x68 && (minor & 7) == 1;
  // Adventure: the fights by scene id (the rest are splashes, cutscenes, endings and the CSS).
  if (major == 0x04) {
    static constexpr uint8_t kFights[] = {0x01, 0x03, 0x09, 0x0A, 0x11, 0x12, 0x19, 0x1B, 0x21, 0x23, 0x25,
                                          0x29, 0x2B, 0x31, 0x3A, 0x3B, 0x41, 0x49, 0x51, 0x53, 0x59, 0x5C};
    for (uint8_t id : kFights) if (minor == id) return true;
    return false;
  }
  // All-Star: every scene below the endings is a fight or the rest area, which is one too.
  if (major == 0x05) return minor < 0x68;
  // Target Test, Home-Run Contest and Multi-Man Melee: minor 0 is the CSS, minor 1 the stage.
  if (major == 0x0F || (major >= 0x20 && major <= 0x26)) return minor == 1;
  // VS and its variants (Special Melee included): CSS 0, SSS 1, the match and what follows from 2.
  const bool match_mode = major == 0x02 || (major >= 0x10 && major <= 0x13) || major == 0x1B || major == 0x1C ||
                          (major >= 0x1D && major <= 0x1F);
  return match_mode && minor >= 2;
}

// What the app hears as a match (yg {"match":1}): frame_in_match without the screens that follow a
// VS match. The lobby chip hides during the fight and comes back on the results screen, which is
// minor 4 and up in VS and its variants (2 the match, 3 sudden death).
inline bool frame_in_app_match(const Frame& f) {
  if (!frame_in_match(f)) return false;
  const uint8_t major = f.scene_major;
  const bool vs_family = major == 0x02 || (major >= 0x10 && major <= 0x13) || major == 0x1B || major == 0x1C ||
                         (major >= 0x1D && major <= 0x1F);
  return !vs_family || f.scene_minor <= 3;
}

// A mod can draw a perspective HUD before the world. Prefer a fighter's camera so that HUD
// neither receives temporal scene filtering nor follows the world's sub-frame camera motion.
inline const DrawCall* frame_scene_draw(const Frame& f) {
  const DrawCall* fallback = nullptr;
  for (const auto& d : f.draws) {
    if (d.xf_regs[0x26] != 0) continue;
    if (!fallback) fallback = &d;
    if (d.owner_player < 6 && d.skinned) return &d;
  }
  return fallback;
}

// Per-frame match scene filter for the Arcade look's 2D camera and plain/grid backdrop.
// Only draws of the world camera in a running match are touched, so menus, the HUD and the pause
// screen always draw as the game made them. Display only: guest memory is untouched.
struct MatchSceneFilter {
  uint32_t projection[6] = {};  // XF 0x1020..0x1025 of the world camera
  float fighter_far = 0;        // the farthest fighter's view-space z (negative, the camera looks down -z)
  bool have_fighters = false;
  bool in_match = false;        // a running match with a world camera (projection is set)
  float plane_z = 0;            // Arcade look "2D camera": the fighters' view-space z (median of their bones), 0 = none yet
  bool backdrop_off = false;    // stage backdrops are skipped for the Arcade look's grid backdrop
};
// Arcade look "2D camera" (gx_shader.cpp build_projection): the world camera becomes orthographic,
// matching the perspective picture on the plane the fighters stand on. Display only. Header only:
// tests link the frame filter without the rest of gx.
inline std::atomic<bool>& arcade_camera_2d_slot() { static std::atomic<bool> on{false}; return on; }
inline void set_arcade_camera_2d(bool on) { arcade_camera_2d_slot().store(on, std::memory_order_relaxed); }
inline bool arcade_camera_2d_active() { return arcade_camera_2d_slot().load(std::memory_order_relaxed); }
// The Arcade preset's grid and backdrop colors.
constexpr uint32_t kArcadeGridColor = 0x3A4458, kArcadeBackdropColor = 0x1E2430;
inline std::atomic<bool>& arcade_backdrop_enabled() { static std::atomic<bool> on{false}; return on; }
inline void publish_arcade_look(bool on) {
  set_arcade_display(ArcadeSource::Settings, on ? kArcadeGameBits | kArcadeCamera2d | kArcadeComboCounter : 0u);
  arcade_backdrop_enabled().store(on, std::memory_order_relaxed);
}
inline uint32_t arcade_clear_colour(bool in_match, uint32_t colour) {
  if (in_match && arcade_backdrop_enabled().load(std::memory_order_relaxed))
    return (colour & 0xFF000000u) | kArcadeBackdropColor;
  return colour;
}
// A stage piece counts as background when all of it lies this many world units behind the
// farthest fighter. Melee plays on the z = 0 plane: platforms, ledges and walls sit within a few
// units of it, scenery is tens to thousands of units back.
constexpr float kArcadeBackdropDepth = 60.0f;

// MELEE_TEST_ARCADE_LOG=1 (tests): on the 200th match frame with the 2D camera on, every draw of the
// world camera's projection with its depth, so the draws the camera must leave alone can be told apart.
void arcade_debug(const Frame& f, const MatchSceneFilter& e);
inline bool match_world_draw(const MatchSceneFilter& e, const DrawCall& d) {
  return e.backdrop_off && d.xf_regs[0x26] == 0 &&
         std::memcmp(e.projection, &d.xf_regs[0x20], sizeof e.projection) == 0;
}
inline MatchSceneFilter match_scene_filter_build(const Frame& f) {
  MatchSceneFilter e;
  if (!frame_in_match(f)) return e;
  const DrawCall* scene = frame_scene_draw(f);
  if (!scene) return e;
  // The world camera is known in every match, for Arcade's 2D camera and backdrop.
  std::memcpy(e.projection, &scene->xf_regs[0x20], sizeof e.projection);
  e.in_match = true;
  if (arcade_camera_2d_active()) {
    // The 2D camera keeps the picture exact on the fighters' plane: the median depth of the world
    // camera's skinned bones (fighters, and the odd skinned stage piece, which the median outvotes).
    // With nothing skinned in view (a cut-in) the last plane is kept, so the picture does not jump.
    static float last_plane = 0;
    static std::vector<float> depths;
    depths.clear();
    for (const auto& d : f.draws) {
      if (!d.skinned || d.xf_regs[0x26] != 0 || std::memcmp(e.projection, &d.xf_regs[0x20], sizeof e.projection) != 0) continue;
      const int row = (int)(d.matrix_index_a & 0x3F);
      if (row + 2 >= 64) continue;
      const float z = d.posMatrices[(row + 2) * 4 + 3];
      if (std::isfinite(z) && z < -1.0f) depths.push_back(z);
    }
    if (!depths.empty()) {
      std::nth_element(depths.begin(), depths.begin() + depths.size() / 2, depths.end());
      last_plane = depths[depths.size() / 2];
    }
    e.plane_z = last_plane;
    arcade_debug(f, e);
  }
  e.backdrop_off = arcade_backdrop_enabled().load(std::memory_order_relaxed);
  if (!e.backdrop_off) return e;
  // The play plane's depth: the nearest skinned model of the world camera, which is a fighter.
  // A skinned piece of scenery further back (Whispy, a crowd) only moves this nearer the camera
  // if nothing else is skinned, and then the rule skips less, never more.
  for (const auto& d : f.draws) {
    if (!d.skinned || !match_world_draw(e, d)) continue;
    const int row = (int)(d.matrix_index_a & 0x3F);
    if (row + 2 >= 64) continue;
    const float z = d.posMatrices[(row + 2) * 4 + 3];
    if (!std::isfinite(z)) continue;
    if (!e.have_fighters || z > e.fighter_far) e.fighter_far = z;
    e.have_fighters = true;
  }
  return e;
}
// The filter of the frame being drawn, for gx_shader.cpp build_projection (2D camera).
// Set by match_scene_filter on the renderer's thread.
inline MatchSceneFilter& match_scene_filter_slot() { static MatchSceneFilter f; return f; }   // header only: tests link gx_shader alone
inline void set_match_scene_filter(const MatchSceneFilter& e) { match_scene_filter_slot() = e; }
inline const MatchSceneFilter& match_scene_filter_current() { return match_scene_filter_slot(); }
inline MatchSceneFilter match_scene_filter(const Frame& f) {
  const MatchSceneFilter e = match_scene_filter_build(f);
  set_match_scene_filter(e);
  return e;
}
// Arcade plain/grid background: a piece of the stage that lies wholly behind the play plane.
// Fighters and items (they have an owner or are skinned) never count, nor does anything off the
// world camera. With no fighter in view (a cut-in, the results walk-off) nothing is skipped.
inline bool arcade_backdrop_draw(const MatchSceneFilter& e, const Frame& f, const DrawCall& d) {
  // Scenery the game itself names (Whispy, Fountain of Dreams' trees, Yoshi's Story's clouds): off
  // whatever its depth, which on those stages is the fighters' own.
  if (e.backdrop_off && e.have_fighters && d.stage_map != 0xFF && (d.stage_map & 0x80) && match_world_draw(e, d)) return true;
  if (!e.backdrop_off || !e.have_fighters || d.owner_player != 0xFF || d.skinned || !match_world_draw(e, d)) return false;
  // The frame's own vertices: a stage piece is rigid, so the sub-frame solver never rewrites them.
  const Vertex* v = d.first_vertex + (size_t)d.vertex_count <= f.vertices.size() ? f.vertices.data() + d.first_vertex : nullptr;
  if (!v || d.vertex_count == 0) return false;
  // A stage map the game marks as holding props close behind the floor (token 0xF7, bit 0x40): those
  // props go from 8 units behind the fighters (Yoshi's Story's trees, Fountain of Dreams' tower).
  const bool tight = d.stage_map != 0xFF && (d.stage_map & 0x40);
  const float limit = e.fighter_far - (tight ? 8.0f : kArcadeBackdropDepth);
  bool seen = false;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  // The piece's extent first. A piece that surrounds the camera (Battlefield's sky sphere, about 1100
  // units across with the camera inside it) is scenery whatever the depth of the point that happens
  // to be in a corner of the view. No stage floor, wall or platform surrounds the camera.
  for (uint32_t i = 0; i < d.vertex_count; ++i) {
    const int row = (int)(v[i].posmtx & 0x3F);
    if (row + 2 >= 64) return false;
    const float* m = &d.posMatrices[row * 4];
    for (int r = 0; r < 3; ++r) {
      const float c = m[r * 4] * v[i].pos[0] + m[r * 4 + 1] * v[i].pos[1] + m[r * 4 + 2] * v[i].pos[2] + m[r * 4 + 3];
      if (!std::isfinite(c)) return false;
      lo[r] = std::min(lo[r], c); hi[r] = std::max(hi[r], c);
    }
  }
  if (lo[0] < 0 && hi[0] > 0 && lo[1] < 0 && hi[1] > 0 && lo[2] < 0 && hi[2] > 0) return true;
  for (uint32_t i = 0; i < d.vertex_count; ++i) {
    const float* m = &d.posMatrices[(int)(v[i].posmtx & 0x3F) * 4];
    float p[3];
    for (int r = 0; r < 3; ++r) p[r] = m[r * 4] * v[i].pos[0] + m[r * 4 + 1] * v[i].pos[1] + m[r * 4 + 2] * v[i].pos[2] + m[r * 4 + 3];
    const float z = p[2];
    if (z >= 0 || std::abs(p[0]) > -z * 1.5f || std::abs(p[1]) > -z * 1.5f) continue;   // out of view
    seen = true;
    if (z >= limit) return false;   // something visible is on the play plane: keep it
  }
  if (seen) return true;
  // Nothing of it in view by its corners: background when all of it lies behind the play plane,
  // or it is a dome or backdrop plane far larger than any stage floor (a floor spanning the screen keeps drawing).
  if (hi[2] < limit) return true;
  return hi[0] - lo[0] > 3000.0f || hi[1] - lo[1] > 3000.0f || hi[2] - lo[2] > 3000.0f;
}
// The answer of arcade_backdrop_draw for draw `index` of frame `f`, remembered for that game frame: an
// uncapped display presents each game frame many times, and the test reads every vertex of a stage piece, so
// it is decided once (the first present) and reused. -1: not decided yet. Renderer thread only.
int8_t& arcade_backdrop_skip_slot(const Frame& f, size_t index);
// One call per draw in every backend: skip stage backdrops when Arcade's plain/grid background is on.
inline bool skip_for_arcade_backdrop(const MatchSceneFilter& e, const Frame& f, const DrawCall& d) {
  if (!e.backdrop_off) return false;
  if (e.in_match && d.frustum_backdrop) return true;
  const size_t index = (size_t)(&d - f.draws.data());
  if (index < f.draws.size()) {
    int8_t& slot = arcade_backdrop_skip_slot(f, index);
    if (slot < 0) slot = arcade_backdrop_draw(e, f, d) ? 1 : 0;
    return slot != 0;
  }
  return arcade_backdrop_draw(e, f, d);   // a copy of a draw, not the frame's own
}

// Marks the next finished frame as discontinuous. Called on the simulation thread when the game's
// state is replaced wholesale (a rollback's savestate load), which only the host knows about.
// rollback: an online rollback, a few frames back on the same match, so fighters may still be
// smoothed through it. Anything else is a hard cut.
void mark_discontinuity(bool rollback = false);
void set_subframes_active(bool active);
bool subframes_active();

// Renderer interface shared by D3D12, D3D11, and future backends. The host calls
// these on the renderer's owning thread. This is internal C++, not the game ABI.
struct RenderOptions;
struct Backend {
  virtual ~Backend() = default;
  virtual PrewarmStats prewarm_stats() const { return {}; }
  // Simulation restart, dispatched synchronously on the backend's owning thread.
  // Unknown backends refuse BEFORE game memory is restored.
  virtual bool supports_game_reset() const { return false; }
  virtual void reset_game_state() {}
  virtual const RenderOptions* presentation_options() const { return nullptr; }
  virtual void resize(int, int) {}
  virtual void presentation_stats(uint32_t* frames, uint32_t* pipelines, uint32_t* textures) const {
    if (frames) *frames = 0;
    if (pipelines) *pipelines = 0;
    if (textures) *textures = 0;
  }
  virtual std::string profile_line() const { return {}; }
  virtual void set_present_deadline(double) {}
  virtual double presentation_wait_seconds() const { return 0; }
  // How long the latest measured shown frame took from the start of its recording here to the GPU
  // finishing it (seconds), with a serial that changes with every new measurement. Without V-Sync
  // that is when it reaches the screen. False where it is not measured.
  virtual bool display_lag(double& seconds, uint64_t& serial) const { (void)seconds; (void)serial; return false; }
  // Tests (MELEE_TEST_SHOWN_TRACE): the moment of the game the next submitted frame shows, host seconds.
  virtual void note_shown_moment(double) {}
  // What the display side reported since the last call (D3D12: DXGI frame statistics), for the
  // "pacing:" line. Called on the render thread.
  virtual std::string display_timing_line() { return "display statistics not available"; }
  // Whether the display follows the frames (G-Sync, FreeSync): 1 it does, 0 it refreshes at a fixed
  // rate, -1 not known (Windows composes the window, or nothing measured yet). Judged from the
  // display's own counts while frames come slower than the refresh: a fixed display still refreshes
  // at its full rate and repeats frames, a variable one refreshes once per frame. Render thread.
  virtual int variable_refresh() const { return -1; }
  // Latency probe (MELEE_TRACE_LATENCY=1 with an input script): the id of the present just made,
  // 0 when this renderer cannot tell when a present reached the screen; then, for that id, when it
  // did on the now_seconds clock: 1 known (*seconds set), 0 not yet, -1 never. Only Vulkan with
  // VK_GOOGLE_display_timing knows (Linux and macOS drivers); OpenGL and Direct3D say -1. Render thread.
  virtual uint64_t probe_present_id() { return 0; }
  virtual int probe_presented(uint64_t, double*) { return -1; }
  // The display's counts could be read at the last look (false while Windows composes the window).
  virtual bool display_counts_readable() const { return false; }
  // From the presentation loop, every frame: the monitor's nominal refresh rate (what the verdict
  // above is judged against), and an explicit scanline-sync request. VRR detection changes the
  // frame cap only; it must not silently turn V-Sync on when the player has switched it off.
  virtual void set_display_refresh(double /*hz*/, bool /*tear_free*/) {}
  // Scanline sync on a fixed-refresh display (vblank_clock.h): the first vertical blank at or after
  // `after` (now_seconds clock) and the refresh period, or false with the reason in `why`. Render thread.
  virtual bool vblank_next(double /*after*/, double /*nominal_hz*/, double* /*when*/, double* /*period*/, std::string* why) {
    *why = "this renderer does not read the vertical blank";
    return false;
  }
  virtual void submit_frame(const Frame& frame) = 0;   // called at XFB copy
  // Queueing backends take the frame's buffers and hand back recycled ones (no copy, no
  // per-frame reallocation on the simulation thread); `frame` comes back cleared either way.
  virtual void submit_and_recycle(Frame& frame) { submit_frame(frame); frame.clear(); }
  // Render `frame` with per-draw transform overrides (one entry per frame.draws element); the
  // default ignores the overrides. Used by the sub-frame presenter for unlocked frame rates.
  virtual void submit_frame(const Frame& frame, const DrawMatrices* overrides) { (void)overrides; submit_frame(frame); }
  // Drain mode: execute the frame's commands (copies, clears, uploads) but do not blit or present it.
  virtual void set_skip_present(bool) {}
  // Offline recording: render to the output buffer and read RGB without a display present.
  virtual bool record_frame(const Frame&, const DrawMatrices*, std::vector<uint8_t>&) { return false; }
  // A submit that may be cut short: while `cancel` is set, the renderer polls it between draws and,
  // once it answers true, records no more of the frame and does not present it (the frame's clears
  // still run, so the next frame starts from an empty EFB). Only for a repeated present of a frame
  // already shown once: its texture copies exist from that first present. submit_cancelled() says
  // whether the last submit ended that way. Renderers that cannot do it never cancel.
  virtual void set_submit_cancel(const std::function<bool()>*) {}
  virtual bool submit_cancelled() const { return false; }
  virtual double submit_cancel_time() const { return 0.0; }   // latency trace: when the last cancel was noticed (now_seconds)
};

void init(Backend* backend);
bool supports_game_reset();
std::function<void()> capture_boot_state();
void write_fifo(uint32_t value, int bytes);   // write-gather pipe byte stream
void write_fifo_bytes(const uint8_t* data, size_t bytes);   // the same stream in bulk, big-endian as the pipe carries it
void stats(uint64_t* commands, uint64_t* draws, uint64_t* vertices, uint32_t* efb_copies);
// The share of stats()' draws and vertices recorded inside display lists (models, stages); the rest
// is immediate-mode geometry (effects, HUD, text). Cumulative, like stats().
void display_list_stats(uint64_t* draws, uint64_t* vertices);
void set_native_draw_audit(bool enabled);
void native_render_scope_event(const NativeRenderScopeEvent& event);
NativeDrawAuditStats native_draw_audit_stats();
bool native_draw_audit_enabled();
void set_native_pose_capture_enabled(bool enabled);
bool native_pose_capture_enabled();
// Whether the renderer is presenting authored sub-frames right now (set every loop by the render
// thread). Pose capture runs only when the renderer can use those snapshots.
void set_authored_capture_wanted(bool wanted);
bool authored_capture_wanted();
void native_pose_snapshot(const ::MuNativePoseSnapshot* snapshot);
std::shared_ptr<const AuthoredPose> active_native_authored_pose();
bool active_native_scope_is_skinned();
// Reset draw owners and stage tags before starting the game.
void reset_native_render_owners();
// Predict ahead glides each fighter back as one piece, so it needs to know which draws are whose:
// on, draw owners are tracked whatever the looks need (subframe.cpp).
void set_predict_owners(bool on);
bool predict_owners();
NativePoseBridgeStats native_pose_bridge_stats();
void finish_native_pose_scope(uint32_t scope_id);
const uint8_t* tmem();

}  // namespace gx
