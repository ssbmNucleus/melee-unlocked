// Round-trip one frame's draw input. No GPU and no game.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "frame_record.h"
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace host {
void log(const char*, ...) {}
}
static int fail(const std::string& why) {
  std::fprintf(stderr, "frame record: %s\n", why.c_str());
  return 1;
}

gx::Frame rich_frame() {
  gx::Frame frame;
  gx::frame_record::fill_synthetic(frame);
  frame.source_retrace = 12; frame.source_match_frame = 3; frame.scene_major = 2; frame.scene_minor = 2;
  auto names = std::make_shared<std::array<std::string, 4>>();
  (*names)[0] = "Red"; (*names)[1] = "Blue"; (*names)[2] = "Nana";
  frame.player_names = names;
  auto& hud = frame.hud_players[0];
  hud.present = hud.tag_visible = hud.stunned = true;
  hud.damage = 42; hud.tag_x = 12.5f; hud.combo_link = 1; hud.percent = 42.5f; hud.nana_damage = 7; hud.team = 0;
  frame.hud_players[1].stocks = 2;
  gx::DrawCall again = frame.draws[0];
  again.identity = 9; again.viewport_x = 3;
  again.textures[1] = again.textures[0]; again.textures[1].addr = 0x2000;
  auto other = std::make_shared<gx::TextureSnapshot>();
  other->image = {1, 2, 3, 4}; other->palette = {9, 8, 7}; other->hash = 0x1111;
  again.textures[2].used = true; again.textures[2].data = other;
  again.textures[2].addr = 0x3000; again.textures[2].width = again.textures[2].height = 2;
  again.xf_regs[0x10] = 0xabcde; again.bp.reg[gx::BP_ZMODE] = 0x99;
  frame.draws.push_back(again);
  frame.commands.push_back({gx::FrameCommand::Draw, 1});
  return frame;
}

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
  std::string error;
  if (argc == 3 && std::string(argv[1]) == "--write") {
    gx::Frame frame;
    gx::frame_record::fill_synthetic(frame);
    if (!gx::frame_record::save(frame, argv[2], &error)) return fail(error);
    std::puts(argv[2]);
    return 0;
  }
  if (argc != 1 && argc != 2) return fail("usage: frame_record_test [--write file] [golden.mfr1]");
  std::string path;
  if (gx::frame_record::parse_spec("scene:0x02:0:D:\\frames\\css.mfr1", &path, &error) == false || path != "D:\\frames\\css.mfr1")
    return fail(error.empty() ? "scene spec" : error);
  if (gx::frame_record::parse_spec("scene:2:2@140:D:\\frames\\shield.mfr1", &path, &error) == false || path != "D:\\frames\\shield.mfr1")
    return fail(error.empty() ? "scene offset spec" : error);
  if (gx::frame_record::parse_spec("4:menu.mfr1", &path, &error) == false || path != "menu.mfr1")
    return fail("presented-frame spec");
  if (gx::frame_record::parse_spec("0:nope.mfr1", &path, &error)) return fail("frame 0 was accepted");
  if (!gx::frame_record::parse_spec("scene:08:1:x", &path, &error) || path != "x")
    return fail(error.empty() ? "scene 08 should be decimal 8, not octal" : error);
  if (gx::frame_record::parse_spec("scene:256:0:x", &path, &error)) return fail("scene major 256 was accepted");

  gx::Frame original = rich_frame();
  const auto file = std::filesystem::temp_directory_path() / "mu-frame-record-test.mfr1";
  if (!gx::frame_record::save(original, file.u8string(), &error)) return fail(error);
  const auto bytes = read_file(file);
  if (argc == 2 && bytes != read_file(argv[1])) return fail("golden bytes changed");
  gx::Frame loaded;
  if (!gx::frame_record::load(file.u8string(), loaded, &error)) return fail(error);
  std::string why;
  if (!gx::frame_record::same_draw_input(original, loaded, &why)) return fail(why);
  if (loaded.draws[1].textures[0].data != loaded.draws[1].textures[1].data) return fail("repeated texture reference");
  if (!gx::frame_record::save(loaded, file.u8string(), &error) || read_file(file) != bytes)
    return fail(error.empty() ? "second write changed the bytes" : error);
  auto corrupt = bytes;
  corrupt.resize(bytes.size() / 2);
  { std::ofstream out(file, std::ios::binary); out.write(reinterpret_cast<const char*>(corrupt.data()), std::streamsize(corrupt.size())); }
  if (gx::frame_record::load(file.u8string(), loaded, &error) || error.find("truncated") == std::string::npos)
    return fail(error.empty() ? "truncated record was accepted" : error);
  corrupt = bytes;
  corrupt.push_back(0xAB);
  { std::ofstream out(file, std::ios::binary); out.write(reinterpret_cast<const char*>(corrupt.data()), std::streamsize(corrupt.size())); }
  if (gx::frame_record::load(file.u8string(), loaded, &error) || error.find("trailing") == std::string::npos)
    return fail(error.empty() ? "trailing byte was accepted" : error);
  original.widescreen_aspect = 16.0f / 10.0f;
  if (!gx::frame_record::save(original, file.u8string(), &error) ||
      !gx::frame_record::load(file.u8string(), loaded, &error)) return fail(error);
  if (!gx::frame_record::same_draw_input(original, loaded, &why)) return fail(why);
  original.draws[0].fighter_tint = 0x9947FF30;
  for (float aspect : {16.0f / 9.0f, 0.0f}) {
    original.widescreen_aspect = aspect;
    if (!gx::frame_record::save(original, file.u8string(), &error) ||
        !gx::frame_record::load(file.u8string(), loaded, &error)) return fail(error);
    if (!gx::frame_record::same_draw_input(original, loaded, &why)) return fail(why);
    if (loaded.draws[0].fighter_tint != 0x9947FF30 || loaded.draws[1].fighter_tint != 0)
      return fail("fighter tint was lost or carried over onto an untinted draw");
  }
  std::error_code remove_error;
  std::filesystem::remove(file, remove_error);
  std::puts("frame record round-trip passed");
  return 0;
}
