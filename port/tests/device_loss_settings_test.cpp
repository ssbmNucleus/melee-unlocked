// Direct3D 11 after a lost graphics device (device_loss_settings.h): only running out of graphics memory
// lowers the saved video settings, the internal resolution becomes half the one in use (never Auto, never
// below Native), and the next start is told what changed (client ticket 41).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "device_loss_settings.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace {

int failures = 0;
void expect(bool ok, const char* what) {
  if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

}  // namespace

int main() {
  using namespace gx::device_loss;

  // Which failures count: only E_OUTOFMEMORY, from a texture or as the removed device's reason.
  expect(out_of_memory(0x8007000Eu), "E_OUTOFMEMORY is out of graphics memory");
  expect(!out_of_memory(0x80070057u), "E_INVALIDARG (a texture the card refuses) is not");
  expect(!out_of_memory(0x887A0005u), "DXGI_ERROR_DEVICE_REMOVED is not");
  expect(!out_of_memory(0x887A0006u), "DXGI_ERROR_DEVICE_HUNG is not");
  expect(!out_of_memory(0x887A0007u), "DXGI_ERROR_DEVICE_RESET is not");
  expect(!out_of_memory(0x887A0020u), "DXGI_ERROR_DRIVER_INTERNAL_ERROR is not");
  expect(!out_of_memory(0u), "S_OK is not");

  // Whether a loss lowers the settings: a texture that did not fit, or a device removed for memory.
  expect(lowers_settings(1, 0u), "a texture out of memory earlier lowers them");
  expect(lowers_settings(0, 0x8007000Eu), "a device removed for memory lowers them");
  expect(!lowers_settings(0, 0x887A0006u), "a hung GPU with no texture out of memory only restarts");
  expect(!lowers_settings(0, 0x887A0005u), "a plain removal only restarts");
  expect(!lowers_settings(0, 0u), "a loss with no reason only restarts");

  // The EFB and MSAA targets: out of graphics memory lowers the settings and starts again; a size or
  // format the card refuses, or a lost device (its own path), does not.
  expect(target_lowers_settings(0x8007000Eu), "an EFB or MSAA target out of memory lowers them");
  expect(!target_lowers_settings(0x80070057u), "an EFB or MSAA target the card refuses does not");
  expect(!target_lowers_settings(0x887A0005u), "a target failing on a removed device goes the lost-device way");
  expect(!target_lowers_settings(0u), "S_OK does not");

  // The new internal resolution: half the one in use, at least Native, at most the settings' largest.
  const int cases[][2] = {{1, 1}, {2, 1}, {3, 1}, {4, 2}, {5, 2}, {6, 3}, {8, 4}, {16, 8}, {25, 8}, {0, 1}, {-3, 1}};
  for (const auto& c : cases) {
    char what[96];
    std::snprintf(what, sizeof what, "internal %dx in use becomes %dx (got %dx)", c[0], c[1], lowered_scale(c[0]));
    expect(lowered_scale(c[0]) == c[1], what);
  }
  for (int in_use = 1; in_use <= 40; ++in_use) {
    const int next = lowered_scale(in_use);
    expect(next >= 1, "never Auto (0)");
    expect(next <= in_use, "never heavier than the scale in use");
    expect(next <= kMaxSavedScale, "never past the largest saved scale");
  }

  // The lines added to the settings file: that scale, MSAA and SSAA off, nothing Auto.
  expect(settings_lines(2) == "\nscale 2\nmsaa 1\nssaa 1\n", "settings lines for 2x");
  expect(settings_lines(1) == "\nscale 1\nmsaa 1\nssaa 1\n", "settings lines for Native");
  expect(settings_lines(lowered_scale(1)).find("scale 0") == std::string::npos, "Auto is never written");

  // The notice the next start shows names the new resolution the way Settings > Video does.
  const std::string native = notice(1), twice = notice(2);
  expect(native.find("ran out of memory") != std::string::npos, "the notice says why");
  expect(native.find("internal resolution Native") != std::string::npos, "Native by name");
  expect(twice.find("internal resolution 2x") != std::string::npos, "2x by name");
  expect(twice.find("MSAA and SSAA off") != std::string::npos, "says MSAA and SSAA are off");
  expect(twice.find("Settings > Video") != std::string::npos, "says where to change them");
  expect(twice.find('\n') == std::string::npos, "one line");
  expect(resolution_name(1) == "Native" && resolution_name(3) == "3x", "resolution names as Settings > Video has them");

  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("device loss settings: all checks passed\n");
  return 0;
}
