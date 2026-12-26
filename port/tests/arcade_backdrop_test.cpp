// Arcade backdrop draw filter and match-scene classification (frame_in_match / frame_in_app_match).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_core.h"

#include <cstdio>
#include <cstdlib>

namespace gx {
void arcade_debug(const Frame&, const MatchSceneFilter&) {}
int8_t& arcade_backdrop_skip_slot(const Frame&, size_t) { static int8_t s; s = -1; return s; }
}  // namespace gx

static int g_failures = 0;
static void check(bool ok, const char* message) {
  if (!ok) { std::fprintf(stderr, "arcade backdrop test failed: %s\n", message); ++g_failures; }
}

// A camera at view-space origin looking down -z. Every draw uses position matrix row 0: identity
// rotation and a translation of (0, 0, tz), so a vertex at model z lands at view z = z + tz.
static gx::DrawCall draw(float tz, uint32_t first, uint32_t count, uint8_t owner, bool skinned, uint32_t camera_word) {
  gx::DrawCall d{};
  for (int r = 0; r < 3; ++r) d.posMatrices[r * 4 + r] = 1.0f;
  d.posMatrices[2 * 4 + 3] = tz;
  d.first_vertex = first; d.vertex_count = count;
  d.owner_player = owner; d.skinned = skinned;
  d.xf_regs[0x20] = camera_word;   // the world camera's projection word
  return d;
}

int main() {
  constexpr float kCamera = -300.0f;   // the fighters stand 300 units in front of the camera
  gx::Frame f;
  f.scene_major = 0x02; f.scene_minor = 0x02;   // a VS match
  f.vertices.resize(12, gx::Vertex{});
  for (auto& v : f.vertices) { v.pos[0] = v.pos[1] = v.pos[2] = 0; v.posmtx = 0; }
  // Two vertices of the platform reach 10 units back; the backdrop is wholly 500 units back.
  f.vertices[1].pos[2] = -10.0f;
  f.draws.push_back(draw(kCamera, 0, 3, 0, true, 0x1234));            // 0: fighter
  f.draws.push_back(draw(kCamera, 0, 3, 0xFF, false, 0x1234));        // 1: platform (stage)
  f.draws.push_back(draw(kCamera - 500.0f, 3, 3, 0xFF, false, 0x1234)); // 2: backdrop (stage)
  f.draws.push_back(draw(kCamera - 500.0f, 6, 3, 0xFF, false, 0x9999)); // 3: same depth, another camera (HUD)
  f.draws.push_back(draw(kCamera - 500.0f, 9, 3, 0, false, 0x1234));    // 4: same depth, owned by a player (item)
  f.draws.push_back(draw(kCamera - 40.0f, 0, 3, 0xFF, false, 0x1234));  // 5: 40 back: inside the margin, kept

  gx::arcade_backdrop_enabled().store(false, std::memory_order_relaxed);
  const gx::MatchSceneFilter off = gx::match_scene_filter(f);
  check(!gx::skip_for_arcade_backdrop(off, f, f.draws[2]), "backdrop off skips nothing");

  gx::arcade_backdrop_enabled().store(true, std::memory_order_relaxed);
  const gx::MatchSceneFilter on = gx::match_scene_filter(f);
  check(on.have_fighters, "arcade backdrop finds the fighter");
  check(!gx::skip_for_arcade_backdrop(on, f, f.draws[0]), "the fighter is kept");
  check(!gx::skip_for_arcade_backdrop(on, f, f.draws[1]), "the platform is kept");
  check(gx::skip_for_arcade_backdrop(on, f, f.draws[2]), "the backdrop is skipped");
  check(!gx::skip_for_arcade_backdrop(on, f, f.draws[3]), "a draw of another camera (the HUD) is kept");
  check(!gx::skip_for_arcade_backdrop(on, f, f.draws[4]), "a draw a player owns is kept");
  check(!gx::skip_for_arcade_backdrop(on, f, f.draws[5]), "scenery near the play plane is kept");

  // Outside a match (the character select) nothing changes.
  gx::Frame menu = f; menu.scene_minor = 0x00;
  check(!gx::skip_for_arcade_backdrop(gx::match_scene_filter(menu), menu, menu.draws[2]), "menus are never touched");

  // With no fighter in view nothing is skipped (there is no play plane to measure from).
  gx::Frame empty = f; empty.draws.erase(empty.draws.begin());
  check(!gx::skip_for_arcade_backdrop(gx::match_scene_filter(empty), empty, empty.draws[1]), "no fighter, no skipping");

  // With Visual effects, Lightweight and Looks gone, the draw-boundary filter keeps every match
  // visual under both the default stage and Arcade backdrop.
  {
    constexpr uint8_t kModelEffectOwner = 0xFC, kGameplayOwner = 0xFD, kEffectOwner = 0xFE;
    struct KeptVisual {
      const char* name;
      float tz;
      uint8_t owner;
      bool skinned;
      uint32_t camera_word;
      uint32_t blendmode;
      uint32_t zmode;
      bool textured;
    };
    const KeptVisual visuals[] = {
        {"fighter",              kCamera,          0,                 true,  0x1234, 0,             0x07, false},
        {"additive spark",       kCamera - 500.0f, kEffectOwner,      false, 0x1234, 0x0429,        0x07, false},
        {"world overlay",        kCamera,          0xFF,              false, 0x1234, 0x04A9,        0x00, false},
        {"perspective HUD text", kCamera - 500.0f, 0xFF,              false, 0x9999, 0x04A9,        0x00, false},
        {"shield",               kCamera - 500.0f, 0,                 false, 0x1234, 1 | (5u << 5), 0x01, false},
        {"gameplay projectile",  kCamera - 500.0f, kGameplayOwner,    false, 0x1234, 1 | (1u << 5), 0x00, false},
        {"model-effect texture", kCamera - 500.0f, kModelEffectOwner, false, 0x1234, 1 | (1u << 5), 0x01, true},
    };
    gx::Frame kept;
    kept.scene_major = 0x02; kept.scene_minor = 0x02;
    kept.vertices.resize(3, gx::Vertex{});
    for (const auto& v : visuals) {
      gx::DrawCall d = draw(v.tz, 0, 3, v.owner, v.skinned, v.camera_word);
      d.bp.reg[gx::BP_BLENDMODE] = v.blendmode;
      d.bp.reg[gx::BP_ZMODE] = v.zmode;
      if (v.textured) {
        d.textures[0].addr = 0x1000;
        d.textures[0].width = d.textures[0].height = 4;
        d.textures[0].format = 3;
        d.textures[0].used = true;
      }
      kept.draws.push_back(d);
    }
    for (bool on : {false, true}) {
      gx::arcade_backdrop_enabled().store(on, std::memory_order_relaxed);
      const gx::MatchSceneFilter filter = gx::match_scene_filter(kept);
      for (size_t i = 0; i < kept.draws.size(); ++i)
        check(!gx::skip_for_arcade_backdrop(filter, kept, kept.draws[i]), visuals[i].name);
    }
  }
  gx::arcade_backdrop_enabled().store(false, std::memory_order_relaxed);

  // Which scenes are matches (frame_in_match), from the game's own scene tables. The 1P modes'
  // first fights used to count as menus (B-526: pausing there lost the smooth pause zoom).
  auto in_match = [](uint8_t major, uint8_t minor) { gx::Frame s; s.scene_major = major; s.scene_minor = minor; return gx::frame_in_match(s); };
  check(in_match(0x02, 0x02) && !in_match(0x02, 0x00) && !in_match(0x02, 0x01), "VS: match from minor 2");
  check(in_match(0x03, 0x01) && in_match(0x03, 0x09) && in_match(0x03, 0x51), "Classic: every fight, the first included");
  check(!in_match(0x03, 0x00) && !in_match(0x03, 0x08) && !in_match(0x03, 0x70) && !in_match(0x03, 0x69), "Classic: splashes, game over and the CSS are not");
  check(in_match(0x04, 0x01) && in_match(0x04, 0x53) && in_match(0x04, 0x5C), "Adventure: fights, the first included");
  check(!in_match(0x04, 0x00) && !in_match(0x04, 0x02) && !in_match(0x04, 0x52) && !in_match(0x04, 0x70), "Adventure: intros, cutscenes and the CSS are not");
  check(in_match(0x05, 0x00) && in_match(0x05, 0x01) && in_match(0x05, 0x60) && !in_match(0x05, 0x70), "All-Star: rest area and fights, not the CSS");
  check(in_match(0x0F, 0x01) && !in_match(0x0F, 0x00), "Target Test: the stage, not the CSS");
  check(in_match(0x21, 0x01) && in_match(0x26, 0x01) && in_match(0x20, 0x01) && !in_match(0x21, 0x00), "Multi-Man and Home-Run: the stage");
  check(in_match(0x1F, 0x02) && !in_match(0x1F, 0x01), "Special Melee: match from minor 2");
  check(in_match(0x08, 0x02) && in_match(0x2B, 0x01) && !in_match(0x01, 0x00), "online, events and menus as before");
  // What the app hears as a match (yg {"match":1}): the fight and sudden death, not VS results.
  auto app_match = [](uint8_t major, uint8_t minor) { gx::Frame s; s.scene_major = major; s.scene_minor = minor; return gx::frame_in_app_match(s); };
  check(app_match(0x02, 0x02) && app_match(0x02, 0x03) && !app_match(0x02, 0x04) && !app_match(0x02, 0x00), "app match: VS fight and sudden death, not results or CSS");
  check(app_match(0x08, 0x02) && !app_match(0x08, 0x00) && app_match(0x03, 0x01) && app_match(0x2B, 0x01), "app match: online, 1P and events as frame_in_match");
  check(!app_match(0x1F, 0x04) && app_match(0x1F, 0x02), "app match: Special Melee results are a menu");

  if (g_failures) return 1;
  std::puts("arcade backdrop test ok");
  return 0;
}
