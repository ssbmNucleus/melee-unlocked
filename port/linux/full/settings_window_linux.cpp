// Linux: the PC settings panel on its own, with no game behind it (--settings-window),
// on an SDL window with an OpenGL context. The panel body is the same settings_frame the game runs.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "test_env.h"
#include "render_options.h"
#include "pc_settings.h"
#include "window.h"
#include "host_input.h"
#include "host_log.h"
#include "settings_window_instance.h"
#include "settings_runtime.h"
#include <SDL.h>
#ifdef __APPLE__
#include <OpenGL/gl3.h>
#else
#include <GL/glew.h>
#endif
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace app {

namespace {
constexpr int kBaseWidth = 860, kBaseHeight = 700;

// MELEE_TEST_SETTINGS_SHOT=<file.bmp> (tests): a few frames hidden, the last one written, then out.
void save_test_shot(const std::string& path, int w, int h) {
  std::vector<uint8_t> rgba((size_t)w * h * 4);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  const uint32_t row = (uint32_t)w * 4, size = row * (uint32_t)h;
  uint8_t header[54] = {'B', 'M'};
  auto put32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) header[at + i] = (uint8_t)(v >> (8 * i)); };
  put32(2, 54 + size); put32(10, 54); put32(14, 40); put32(18, (uint32_t)w); put32(22, (uint32_t)h);
  header[26] = 1; header[28] = 32; put32(34, size);
  std::fwrite(header, 1, sizeof header, f);
  for (int y = 0; y < h; ++y)   // BMP rows run bottom to top, as glReadPixels returns them
    for (int x = 0; x < w; ++x) {
      const uint8_t* p = &rgba[((size_t)y * w + x) * 4];
      const uint8_t bgra[4] = {p[2], p[1], p[0], 255};
      std::fwrite(bgra, 1, 4, f);
    }
  std::fclose(f);
  host::log("settings: test shot %dx%d written to %s", w, h, path.c_str());
}
}  // namespace

int run_settings_window(gx::RenderOptions& options, unsigned long standby_parent, unsigned long game_parent,
                        std::function<void()> reload, bool hidden) {
  (void)standby_parent;   // no standby on Linux: the window is started when it is wanted
  (void)reload;
  host::SettingsWindowInstance instance(options.settings_path, game_parent);
  if (!instance.acquire()) return 0;
  const char* shot_env = host::test_env::getenv("MELEE_TEST_SETTINGS_SHOT");
  const std::string shot = shot_env ? shot_env : "";
  int width = kBaseWidth, height = kBaseHeight;
  if (const char* size = host::test_env::getenv("MELEE_TEST_SETTINGS_SIZE")) {
    int w = 0, h = 0;
    if (std::sscanf(size, "%dx%d", &w, &h) == 2) {
      width = std::clamp(w, 450, 2000);
      height = std::clamp(h, 320, 1600);
    }
  }
  gx::settings_fill_window(true);
  host::window_set_escape_closes(false);
  void* window = host::window_create(width, height, L"Nucleus Unlocked Settings", !hidden && shot.empty());
  if (!window) { host::log("settings: cannot create a window"); return 1; }
  instance.attach(window);
  SDL_Window* sdl = static_cast<SDL_Window*>(window);
  SDL_GLContext context = SDL_GL_CreateContext(sdl);
  if (!context) { host::log("settings: no OpenGL context (%s)", SDL_GetError()); return 1; }
#ifndef __APPLE__
  glewExperimental = GL_TRUE;
  glewInit();
#endif
  glGetError();
  SDL_GL_SetSwapInterval(1);
  // ImGui's SDL backend already reports logical size and drawable scale separately.
  options.pc_settings = true;
  int frames = 0;
  {
    gx::PcSettingsUIGL ui(window, options);
    while (!host::window_closed()) {
      host::window_pump();
      // F1 in a game brought this window forward: it shows that game from now on.
      if (const unsigned long game = instance.pump()) gx::settings_runtime::follow_game(game);
      if (game_parent && !host::settings_process_alive(game_parent)) {
        game_parent = 0;
        gx::settings_request_close();
      }
      gx::settings_runtime::poll_panel();
      host::PadState pads[4];
      host::input_poll(pads);   // the controller display and the port list follow live input here too
      int w = 0, h = 0;
      SDL_GL_GetDrawableSize(sdl, &w, &h);
      ui.begin(options);
      glViewport(0, 0, std::max(w, 1), std::max(h, 1));
      glClearColor(0.06f, 0.08f, 0.12f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      ui.draw();
      if (!shot.empty() && ++frames == 8) { save_test_shot(shot, w, h); break; }
      SDL_GL_SwapWindow(sdl);
      if (!(SDL_GetWindowFlags(sdl) & SDL_WINDOW_INPUT_FOCUS)) std::this_thread::sleep_for(std::chrono::milliseconds(120));
      if (gx::settings_close_requested()) break;
    }
  }
  SDL_GL_DeleteContext(context);
  return 0;
}

}  // namespace app
