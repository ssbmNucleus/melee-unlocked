// Shared ImGui renderer binding, settings dialog, and the game's overlays and Practice menu.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_timing.h"
#include "host_events.h"
#include "host_exit.h"
#include "host_log.h"
#include "pc_settings_internal.h"
#include "settings_window_instance.h"
#include "settings_runtime.h"
#ifdef _WIN32
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_dx12.h"
#endif
#ifdef _WIN32
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
#endif
namespace gx {

static std::string ui_source_asset_path(const char* source, const char* filename) {
  const std::filesystem::path source_asset =
      std::filesystem::path("port/runtime/gx/ui_sources") / source / "assets" / filename;
  if (std::filesystem::exists(source_asset)) return source_asset.string();
  wchar_t module[MAX_PATH]{};
  const DWORD length = GetModuleFileNameW(nullptr, module, MAX_PATH);
  if (length > 0 && length < MAX_PATH) {
    const std::filesystem::path packaged =
#ifdef __APPLE__
        mac_host::resources() / "ui_sources" / source / filename;
#else
        std::filesystem::path(module).parent_path() / "ui_sources" / source / filename;
#endif
    if (std::filesystem::exists(packaged)) return packaged.string();
  }
  return source_asset.string();
}


// The ImGui context and the Win32 platform backend are the same for every renderer backend.
std::atomic<bool> g_textures_dirty{false};
// "texpackoff <name>" per pack the player switched off, written with the rest of the settings.

const bool g_ui_diag = std::getenv("MELEE_UI_DIAG") != nullptr;   // logs settings panel state transitions
ImGuiStyle g_input_overlay_style;   // 0.6.61 look for the controller overlay, set up at context creation
std::atomic<bool> g_fill_window{false};
std::atomic<bool> g_close_requested{false};
std::atomic<bool> g_native_close_requested{false};
bool settings_close_requested() { return g_close_requested.exchange(false, std::memory_order_relaxed); }
void settings_request_close() { g_native_close_requested.store(true, std::memory_order_relaxed); }
void settings_fill_window(bool on) { g_fill_window.store(on, std::memory_order_relaxed); }
std::atomic<int> g_initial_tab{-1};
void settings_set_initial_tab(int tab) { g_initial_tab.store(tab, std::memory_order_relaxed); }
bool settings_fills_window() { return g_fill_window.load(std::memory_order_relaxed); }
// One scale for everything ImGui draws in a frame. The panels are full of pixel literals (item
// widths, column offsets, button sizes, font sizes), so rather than scale each one, the whole frame
// is laid out in smaller units and ImGui's framebuffer scale draws it larger: settings_frame divides
// the display size by the scale, the pointer is divided to match, and the fonts are rasterised at
// the final pixel size, so nothing is stretched.
// g_window_scale is the standalone settings window's, from its monitor's DPI. The game window works
// its own out from its height (game_ui_scale). g_frame_ui_scale is whichever the last frame used.
std::atomic<float> g_window_scale{1.0f};
std::atomic<float> g_frame_ui_scale{1.0f};
ImVec2 g_frame_pixel_size(0, 0);   // the window's client area in pixels, before the division
void settings_set_window_scale(float scale) {
  g_window_scale.store(std::clamp(scale, 1.0f, 4.0f), std::memory_order_relaxed);
}
// The game window: laid out as if it were 1080 pixels high once it is taller than that, so a 1440p
// window draws the panels 1.33 times larger and a 4K one twice. At 1080 and below the scale is
// exactly 1 and nothing changes. MELEE_TEST_UI_SCALE=<scale> (tests) replaces the result, so a
// small hidden run can show the scaled layout.
static float game_ui_scale(float client_height) {
  static const float forced = [] {
    const char* v = host::test_env::getenv("MELEE_TEST_UI_SCALE");
    return v ? std::clamp((float)std::atof(v), 1.0f, 3.0f) : 0.0f;
  }();
  if (forced > 0.0f) return forced;
  return client_height > 1080.0f ? std::min(client_height / 1080.0f, 3.0f) : 1.0f;
}
bool settings_textures_dirty() { return g_textures_dirty.exchange(false, std::memory_order_relaxed); }

void settings_context_create(void* window) {
  IMGUI_CHECKVERSION(); ImGui::CreateContext();
  auto& io = ImGui::GetIO(); io.IniFilename = nullptr;
  // The duplicate-ID tooltip offers a debugger break; without a debugger that click crashed the game.
  io.ConfigDebugHighlightIdConflicts = false; io.ConfigDebugHighlightIdConflictsShowItemPicker = false;
  g_settings_old_font = io.Fonts->AddFontDefault();
  if (settings_fills_window()) {
    settings_desktop_font(io);
    settings_desktop_style(window);
  } else {
#ifdef _WIN32
  if (GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES)
    g_settings_body_font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f);
  if (g_settings_body_font) io.FontDefault = g_settings_body_font;
#else
  // Linux: the body font shipped beside the game (Source Sans 3), else the desktop's usual sans and
  // monospace fonts, else ImGui's own.
  {
    const char* bodies[] = {"Fonts/SourceSans3-Regular.otf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                            "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                            "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"};
    for (const char* path : bodies)
      if (std::filesystem::exists(path)) { g_settings_body_font = io.Fonts->AddFontFromFileTTF(path, 16.0f); break; }
    if (g_settings_body_font) io.FontDefault = g_settings_body_font;
  }
#endif
  const std::string heading_font_path = ui_source_asset_path("gd_melee", "kit/SourceSans3-Black.otf");
  if (std::filesystem::exists(heading_font_path))
    g_settings_heading_font = io.Fonts->AddFontFromFileTTF(heading_font_path.c_str(), 28.0f);
  }
  // ImGui's outline version of the old font, for scaled frames (see settings_old_font). Added last,
  // so the fonts above keep their places, and nothing is rasterised from it until it is used.
  g_settings_old_vector_font = io.Fonts->AddFontDefaultVector();
  settings_input::configure(io);
  if (!settings_fills_window()) {
  ImGui::StyleColorsDark();
  auto& style = ImGui::GetStyle();
  style.Colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.063f, 0.14f, 0.97f);
  style.Colors[ImGuiCol_ChildBg] = ImVec4(0.075f, 0.08f, 0.19f, 0.60f);
  style.Colors[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.16f, 0.30f, 1);
  style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.23f, 0.20f, 0.42f, 1);
  style.Colors[ImGuiCol_Button] = ImVec4(0.22f, 0.18f, 0.38f, 1);
  style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.39f, 0.25f, 0.59f, 1);
  style.Colors[ImGuiCol_CheckMark] = ImVec4(0.85f, 0.57f, 0.98f, 1);
  style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.72f, 0.42f, 0.91f, 1);
  style.WindowRounding = 10.0f; style.ChildRounding = 8.0f;
  style.FrameRounding = 6.0f; style.FramePadding = ImVec2(12, 10);
  style.ItemSpacing = ImVec2(12, 14);
  style.ScaleAllSizes(1.15f);
  }
  // The controller overlay keeps the exact 0.6.61 look (dark style scaled 1.25x, ImGui's own font).
  // The menu redesign above is for the settings panel only; players tune their overlay placement
  // and reading around the old one.
  {
    ImGuiStyle legacy;
    ImGui::StyleColorsDark(&legacy);
    legacy.ScaleAllSizes(1.25f);
    g_input_overlay_style = legacy;
  }
#ifndef _WIN32
  if (SDL_GetWindowFlags(static_cast<SDL_Window*>(window)) & SDL_WINDOW_VULKAN) ImGui_ImplSDL2_InitForVulkan(static_cast<SDL_Window*>(window));
  else ImGui_ImplSDL2_InitForOpenGL(static_cast<SDL_Window*>(window), SDL_GL_GetCurrentContext());
  ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);
  // The window code decides when the pointer shows (window_sdl.inl show_cursor). Without this the
  // SDL backend turned it back on every frame, so it never hid on Linux.
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
  host::window_set_message_callback([](void* w, uint32_t m, uintptr_t, intptr_t) {
    if (m != host::kSdlEventMessage) return false;
    SDL_Event e = *static_cast<SDL_Event*>(w);
    if (settings_fills_window() && (e.type == SDL_QUIT ||
        (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_CLOSE))) {
      g_native_close_requested.store(true, std::memory_order_relaxed);
      return true;
    }
    // The pointer arrives in pixels and a scaled frame is laid out in smaller units.
    if (const float scale = g_frame_ui_scale.load(std::memory_order_relaxed); scale != 1.0f) {
      if (e.type == SDL_MOUSEMOTION) { e.motion.x = (int)std::lround(e.motion.x / scale); e.motion.y = (int)std::lround(e.motion.y / scale); }
      if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) { e.button.x = (int)std::lround(e.button.x / scale); e.button.y = (int)std::lround(e.button.y / scale); }
    }
    ImGui_ImplSDL2_ProcessEvent(&e);
    return false;   // as on Windows: the window still sees every event
  });
}
#else
  ImGui_ImplWin32_Init(window);
  host::window_set_message_callback([](void* w, uint32_t m, uintptr_t a, intptr_t b) {
    // F1 in a game brought this window forward: it shows that game from now on.
    unsigned long game = 0;
    if (settings_fills_window() && host::settings_window_message(w, m, a, &game)) {
      settings_runtime::follow_game(game);
      return true;
    }
    if (m == WM_CLOSE && settings_fills_window()) {
      g_native_close_requested.store(true, std::memory_order_relaxed);
      return true;
    }
    if (settings_fills_window() && (m == WM_SETTINGCHANGE || m == WM_DWMCOLORIZATIONCOLORCHANGED))
      settings_desktop_style(w);
    // The pointer arrives in pixels and a scaled frame is laid out in smaller units (see
    // g_frame_ui_scale), so its position is converted before ImGui reads it. Only this copy changes:
    // the window procedure still has the original message.
    if (m == WM_MOUSEMOVE) {
      if (const float scale = g_frame_ui_scale.load(std::memory_order_relaxed); scale != 1.0f) {
        const long x = std::lround((short)LOWORD(b) / scale), y = std::lround((short)HIWORD(b) / scale);
        b = (intptr_t)MAKELPARAM(x, y);
      }
    }
    return ImGui_ImplWin32_WndProcHandler((HWND)w, m, a, b) != 0;
  });
}
#endif

void settings_context_destroy() {
  host::window_set_message_callback({}); host::window_input_capture(false);
#ifdef _WIN32
  host::window_set_text_input_active(false);
#endif
#ifdef _WIN32
  ImGui_ImplWin32_Shutdown();
#else
  ImGui_ImplSDL2_Shutdown();
#endif
  ImGui::DestroyContext();
}

#ifdef _WIN32
struct PcSettingsUI::Impl {
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
  // One slot per ImGui texture: the font atlas and every skin preview and thumbnail the Mods and
  // Skins lists show (cached for the session). 64 ran out on a large skin library ("descriptor heap
  // exhausted"); 4096 costs about 128 KB.
  std::array<bool, 4096> used{};
  UINT stride = 0;
  SettingsState state;
};


PcSettingsUI::PcSettingsUI(void* window, ID3D12Device* device, ID3D12CommandQueue* queue, const RenderOptions& options)
    : impl_(std::make_unique<Impl>()) {
  auto& state = *impl_;
  (void)options;
  state.state.open = settings_fills_window();   // the panel shows only in the settings window
  settings_context_create(window);
  D3D12_DESCRIPTOR_HEAP_DESC desc{}; desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  desc.NumDescriptors = (UINT)state.used.size(); desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&state.heap)))) host::die("PC settings descriptor heap creation failed");
  state.stride = device->GetDescriptorHandleIncrementSize(desc.Type);
  ImGui_ImplDX12_InitInfo info{}; info.Device = device; info.CommandQueue = queue; info.NumFramesInFlight = 9;
  info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM; info.DSVFormat = DXGI_FORMAT_UNKNOWN;
  info.SrvDescriptorHeap = state.heap.Get(); info.UserData = &state;
  info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* i, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    auto& s = *(Impl*)i->UserData;
    for (size_t slot = 0; slot < s.used.size(); ++slot) if (!s.used[slot]) {
      s.used[slot] = true; *cpu = s.heap->GetCPUDescriptorHandleForHeapStart(); *gpu = s.heap->GetGPUDescriptorHandleForHeapStart();
      cpu->ptr += slot*s.stride; gpu->ptr += slot*s.stride; return;
    }
    host::die("PC settings descriptor heap exhausted");
  };
  info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* i, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    auto& s = *(Impl*)i->UserData;
    size_t slot = (cpu.ptr-s.heap->GetCPUDescriptorHandleForHeapStart().ptr)/s.stride;
    if (slot < s.used.size()) s.used[slot] = false;
  };
  if (!ImGui_ImplDX12_Init(&info)) host::die("PC settings renderer initialization failed");
}

PcSettingsUI::~PcSettingsUI() {
  ImGui_ImplDX12_Shutdown();
  settings_context_destroy();
}

bool PcSettingsUI::begin(RenderOptions& options) {
  ImGui_ImplDX12_NewFrame();
  return settings_frame(impl_->state, options);
}
#endif

bool settings_frame(SettingsState& state, RenderOptions& options) {
  state.fill_window = g_fill_window.load(std::memory_order_relaxed);
  state.page_navigation.active = false;
  settings_page::observer = nullptr;
  slippi::native_practice::Snapshot practice = slippi::native_practice::snapshot();
  const bool practice_nav = state.practice_open;
  // Platform gamepad polling is disabled (Win32 at build time, SDL in settings_context_create).
  // ImGui 1.92.8 polls even with NavEnableGamepad off: clearing that flag alone did not stop
  // XInput's X/menu key or its competing events. Keep the window-switcher fix and practice's
  // selected port by feeding only the routed GameCube-format pad below. Clear stale pad state
  // through HasGamepad when navigation is closed, disconnected or waiting for neutral.
  {
    auto& io = ImGui::GetIO();
    settings_input::navigation(io, state.open || practice_nav || state.fill_window);
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
  }
#ifdef _WIN32
  ImGui_ImplWin32_NewFrame();
#else
  ImGui_ImplSDL2_NewFrame();
#endif
  // The backend has just set the display size in pixels. On a scaled frame (the standalone settings
  // window on a scaled display, the game window above 1080 pixels high) lay it out in smaller units
  // instead and let the framebuffer scale draw it at full size (see g_frame_ui_scale). Rounded up so
  // a panel that fills the window still covers the last pixel row. At a scale of 1 the display size
  // is left alone.
  {
    auto& io = ImGui::GetIO();
    g_frame_pixel_size = io.DisplaySize;
    const float ui_scale = g_fill_window.load(std::memory_order_relaxed) ?
        g_window_scale.load(std::memory_order_relaxed) : game_ui_scale(io.DisplaySize.y);
    // The small allowance keeps float rounding from turning an exact 1080 into 1081.
    if (ui_scale != 1.0f)
      io.DisplaySize = ImVec2(std::ceil(io.DisplaySize.x / ui_scale - 0.001f),
                              std::ceil(io.DisplaySize.y / ui_scale - 0.001f));
#ifdef __APPLE__
    // SDL reports window points and the Retina drawable scale. Preserve both axes
    // so the overlay fills the same framebuffer as the game.
    io.DisplayFramebufferScale.x *= ui_scale;
    io.DisplayFramebufferScale.y *= ui_scale;
#else
    io.DisplayFramebufferScale = ImVec2(ui_scale, ui_scale);
#endif
    g_frame_ui_scale.store(ui_scale, std::memory_order_relaxed);
  }
  // UI navigation is armed only after the selected pad has returned to neutral. A held A that
  // opened no UI cannot click Start, Cancel, or acknowledge a later disconnect.
  host::PadState pads[4]{};
  host::PadState navigation_pads[4]{};
  const bool have_any_pad = host::window_ui_pads(pads, navigation_pads);
  if (!have_any_pad) for (host::PadState& p : pads) p.err = -1;
  host::settings_nav::Pad nav_pads[4];
  for (int i = 0; i < 4; ++i)
    nav_pads[i] = {pads[i].err == 0, pads[i].button, pads[i].stick_x, pads[i].stick_y};
  if (state.practice_release_capture) {
    // The pad that drove the menu back at rest and every button up, or one second at most: a pad
    // that never rests must not keep the game from its controllers (settings_nav.h).
    state.practice_release_seconds += ImGui::GetIO().DeltaTime;
    if (!host::settings_nav::hold_release(nav_pads, std::clamp(state.settings_controller_port, 0, 3),
                                          state.practice_release_seconds)) {
      if (state.practice_release_seconds >= host::settings_nav::kReleaseTimeout)
        for (int i = 0; i < 4; ++i)
          if (host::settings_nav::active(nav_pads[i]))
            host::log("controls: port %d was still held %.0f s after the menu closed (buttons %04X, stick %d,%d); the game has its controllers back",
                      i + 1, host::settings_nav::kReleaseTimeout, pads[i].button, pads[i].stick_x, pads[i].stick_y);
      state.practice_release_capture = false;
    }
  }
  if (!state.practice_release_capture) state.practice_release_seconds = 0.0f;
  const bool nav_active = state.open || practice_nav || state.fill_window;
  // The Practice menu starts on port 1's controller; then it, like the panel, follows the pad that
  // was last picked up, not the first one that reads as active. It used to read one port only, so a
  // second pad in someone's hands could not move it (0.9.97 report).
  if (practice_nav && !state.practice_nav_was) state.settings_controller_port = 0;
  state.practice_nav_was = practice_nav;
  const int followed = host::settings_nav::follow(nav_pads, state.settings_pad_was_at_rest.data(),
                                                  state.settings_controller_port, nav_active);
  state.settings_controller_port = followed;
  int nav_port = followed;
  if (pads[nav_port].err != 0)
    for (int i = 0; i < 4; ++i) if (pads[i].err == 0) { nav_port = i; break; }
  const host::PadState& pad = pads[nav_port];
  const bool have_pad = pad.err == 0;
  state.settings_stick_x = have_pad ? pad.stick_x : 0;
  state.settings_stick_y = have_pad ? pad.stick_y : 0;
  if (nav_active && !state.practice_nav_active) {
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    state.practice_pad_armed = false;
  }
  state.practice_nav_active = nav_active;
  if (!nav_active) state.practice_pad_armed = false;
  else if (!state.practice_pad_armed && have_pad)
    // Only what the menus read must be at rest (A, B, Start, the D-pad and the stick): a held X, Y,
    // L, R or Z, or a pad that reports one, kept the menu from ever listening (0.9.97 report).
    state.practice_pad_armed = (pad.button & 0x130F) == 0 && std::abs(pad.stick_x) < 30 && std::abs(pad.stick_y) < 30;
  if (g_ui_diag && nav_active) {
    static uint32_t last_sig = 0xFFFFFFFFu;
    const uint32_t sig = have_pad ? ((uint32_t)nav_port << 28) ^ pad.button ^
        ((uint32_t)(uint8_t)(pad.stick_x / 20) << 16) ^ ((uint32_t)(uint8_t)(pad.stick_y / 20) << 20) : 0xFFFFFFFEu;
    if (sig != last_sig) {
      last_sig = sig;
      host::log("ui diag: nav pad port %d present %d armed %d buttons %04X stick %d,%d c %d,%d",
                nav_port, (int)have_pad, (int)state.practice_pad_armed, have_pad ? pad.button : 0,
                have_pad ? pad.stick_x : 0, have_pad ? pad.stick_y : 0, have_pad ? pad.sub_x : 0, have_pad ? pad.sub_y : 0);
    }
  }
  // Test runs (MELEE_TEST_PHOB): the PhobGCC menu opens on adapter socket 1 with the panel
  // ("panel": only the Controls tab on that socket, with its Controller test and PhobGCC entries).
  {
    static bool phob_test_opened = false;
    const char* phob_test = host::test_env::getenv("MELEE_TEST_PHOB");
    if (!phob_test_opened && state.open && phob_test && std::strcmp(phob_test, "panel") != 0) { phob_test_opened = true; phob_native_request(0); }  }
  if (!state.open && phob_native_open()) phob_native_close();
  // The PhobGCC menu reads the controller itself: the panel gets none of it.
  if (have_pad && nav_active && state.practice_pad_armed && phob_native_open()) {
    auto& io = ImGui::GetIO();
    for (ImGuiKey k : {ImGuiKey_GamepadStart, ImGuiKey_GamepadBack, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight,
                       ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight})
      io.AddKeyEvent(k, false);
  } else if (have_pad && nav_active && state.practice_pad_armed) {
    auto& io = ImGui::GetIO();
    // Backend navigation keys (including Enter/KeypadEnter) never also become pad keys.
    // Raw `pad` above still owns port following, neutral arming and release capture.
    settings_input::gamepad(io, navigation_pads[nav_port]);
  }
  // Test runs (MELEE_TEST_PANEL_NAV, hidden only): a D-pad press per 8 frames from the string
  // (U D L R, A for the A button, B for B), each logged with where the focus went.
  static int test_nav_step = -1;
  {
    static const char* test_nav = host::test_env::getenv("MELEE_TEST_PANEL_NAV");
    static int test_nav_frame = 0;
    if (test_nav && state.open && test_nav_frame++ >= 120) {
      const int step = (test_nav_frame - 120) / 8, phase = (test_nav_frame - 120) % 8;
      auto& io = ImGui::GetIO();
      io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
      io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
      const char c = step < (int)std::strlen(test_nav) ? test_nav[step] : 0;
      const bool down = phase == 0;
      io.AddKeyEvent(ImGuiKey_GamepadDpadUp, down && c == 'U');
      io.AddKeyEvent(ImGuiKey_GamepadDpadDown, down && c == 'D');
      io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, down && c == 'L');
      io.AddKeyEvent(ImGuiKey_GamepadDpadRight, down && c == 'R');
      io.AddKeyEvent(ImGuiKey_GamepadFaceDown, down && c == 'A');
      io.AddKeyEvent(ImGuiKey_GamepadFaceRight, down && c == 'B');
      test_nav_step = c && phase == 6 ? step : -1;
    }
  }
  if (state.fill_window) settings_test_input();
  // What Escape or B finds, read before NewFrame lets it cancel anything: an active field or a popup.
  const bool escape_cancels = ImGui::GetActiveID() != 0 || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
  ImGui::NewFrame();
  if (ImGui::IsKeyPressed(ImGuiKey_F1, false)) {
    if (state.fill_window) settings_request_close();
    else host::open_settings_window(options.settings_path);
  }
  set_hud_scales(options.stock_hud_scale, options.damage_hud_scale, gecko::option_pal_stock_icons);
  set_fod_reflections(options.fod_reflections);
  set_css_background_free(options.css_background_free);
  set_player_tags_always(options.player_tags_always != 0);
  publish_arcade_look(options.arcade_look);
  static bool test_tab_set = false;
  if (!test_tab_set) {
    test_tab_set = true;
    const int initial = g_initial_tab.load(std::memory_order_relaxed);
    if (initial >= 0) state.active_tab = settings_page_id(initial);
    else if (const char* tab = host::test_env::getenv("MELEE_TEST_SETTINGS_TAB"))
      state.active_tab = settings_page_id(std::atoi(tab));
    else if (const char* tab = host::test_env::getenv("MELEE_SETTINGS_TAB"))
      for (int page : {0, 1, 2, 3, 4, 6})
        if (std::strcmp(tab, settings_page_name(page)) == 0) state.active_tab = page;
  }
  bool tab_pressed = host::window_take_practice_toggle();
  // Screenshot tooling (MELEE_TEST_PRACTICE_PAGE=<page>,<frame>): the Practice panel opens on that
  // page at that frame, wherever the game is.
  {
    static int test_page = -1, test_frame = 0;
    static bool parsed = false;
    if (!parsed) {
      parsed = true;
      if (const char* v = host::test_env::getenv("MELEE_TEST_PRACTICE_PAGE")) std::sscanf(v, "%d,%d", &test_page, &test_frame);
    }
    if (test_page >= 0 && host::retrace_count() >= (uint32_t)test_frame) {
      practice_ui::g_tab_request = test_page;
      test_page = -1;
      state.practice_open = true;
    }
    // Video tooling (MELEE_TEST_PRACTICE_TOUR=<frame>,<frames per page>): the panel opens at that
    // frame, shows every page in turn and closes again.
    static int tour_start = -1, tour_step = 0, tour_page = -1;
    static bool tour_parsed = false;
    if (!tour_parsed) {
      tour_parsed = true;
      if (const char* v = host::test_env::getenv("MELEE_TEST_PRACTICE_TOUR")) std::sscanf(v, "%d,%d", &tour_start, &tour_step);
    }
    if (tour_start >= 0 && tour_step > 0 && host::retrace_count() >= (uint32_t)tour_start) {
      const int page = (int)((host::retrace_count() - (uint32_t)tour_start) / (uint32_t)tour_step);
      if (page != tour_page) {
        tour_page = page;
        if (page < practice_ui::kTabCount) {
          practice_ui::g_tab_request = page;
          state.practice_open = true;
        } else {
          state.practice_open = false;
          state.practice_release_capture = true;
          tour_start = -1;
        }
      }
    }
  }
  if (tab_pressed && !state.open && !state.fill_window && practice.tab_available &&
      !replay_bar::active()) {   // while a replay plays, Tab is its fast forward
    const bool was_open = state.practice_open;
    state.practice_open = !state.practice_open;
    if (!state.practice_open && was_open) state.practice_release_capture = true;
  }
  if (settings_store::collect_game_changes(options))
    state.dirty = true;
  // Ctrl+F2: write the next ~90 presented frames into capture\. For defects that only show in a real
  // session, where scripted runs reproduce nothing: press it while the problem is happening and
  // the frames themselves can be read afterwards.
  // Ctrl+F2 (F2 alone was hit by accident next to F1, and writing 90 frames to disk drops the game
  // to about 20 frames a second while it runs).
  if (ImGui::IsKeyPressed(ImGuiKey_F2, false) && ImGui::GetIO().KeyCtrl) { request_frame_capture(90); host::log("capture: Ctrl+F2, writing the next 90 presented frames into capture\\"); }
  if (settings_store::follow_display_refresh(options))
    state.automatic_save = true;
  {   // the picture's shape as drawn (4:3 with bars, or wider)
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    if (screen.x > 0 && screen.y > 0) host::window_note_picture_aspect(selected_aspect(options, (int)screen.x, (int)screen.y));
  }
  const bool clean_replay = gx::clean_replay_active();   // "Clean replays": nothing of ours over a replay
  training_overlay::draw(!clean_replay && options.native_source &&
                             ((RenderOptions::live_practice_options() & 0x48000u) == 0x48000u) &&
                             !state.fill_window,
                         ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
  if (!clean_replay) net_overlay::draw(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
  replay_bar::draw(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y, state.open || state.practice_open || state.fill_window);
  // Start on the controller closes the settings window from any page.
  if (state.open && !phob_native_open() && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && state.rebind_action < 0)
    state.open = false;
  // B works like Escape: it cancels placement, or in an active field or an open list ImGui cancels
  // that edit (its gamepad cancel) and the window stays open. Otherwise it closes the dialog.
  if (state.open && !phob_native_open() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && state.rebind_action < 0) {
    if (state.place_overlay) state.place_overlay = false;
    else if (escape_cancels) host::log("settings: B canceled the active field");
    else state.open = false;
  }
  // Escape reaches here only in the settings window: in the game window it closes the game
  // (window.cpp). It leaves the PhobGCC menu for the Controls page; while a key is being captured it
  // only cancels the capture (input_poll_capture). In an active field ImGui cancels the edit (a text
  // field gets its old value back) and a popup closes; the window stays open, as a desktop dialog
  // does. Otherwise it closes the window, which saves every pending change.
  if (host::window_take_escape()) {
    if (phob_native_open()) phob_native_close();
    else if (state.place_overlay) state.place_overlay = false;
    else if (escape_cancels) host::log("settings: Escape canceled the active field");
    else if (state.rebind_action < 0) state.open = false;
  }
  // Keep drawing the panel until any pending edit can be saved.
  if (g_native_close_requested.exchange(false, std::memory_order_relaxed)) state.closing = true;
  state.closing |= state.fill_window && !state.open;
  if (state.open) state.practice_open = false;
  if (practice.returning) state.practice_open = false;   // on the way back to Training after an online session
  // The PhobGCC menu (phob_menu.cpp) draws instead of the panel; the panel stays open underneath,
  // so the game keeps its controllers away exactly as with the panel.
  if (state.open && phob_native_open()) {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    PhobNativeIn pin;
    const float aspect = selected_aspect(options, (int)screen.x, (int)screen.y);
    float gw = screen.x, gh = gw / std::max(aspect, 0.1f);
    if (gh > screen.y) { gh = screen.y; gw = gh * aspect; }
    pin.x0 = (screen.x - gw) * 0.5f; pin.y0 = (screen.y - gh) * 0.5f; pin.x1 = pin.x0 + gw; pin.y1 = pin.y0 + gh;
    if (have_pad) { pin.buttons = pad.button; pin.stick_x = pad.stick_x; pin.stick_y = pad.stick_y; }
    pin.armed = state.practice_pad_armed;
    pin.time = ImGui::GetTime();
    const PhobNativeOut pout = phob_native_frame(pin);
    if (pout.back_to_panel) { phob_native_close(); state.practice_pad_armed = false; }
    // The Start that closed it must not reach the game (it would pause): hold the controllers until let go.
    if (pout.close_all) { phob_native_close(); state.open = false; state.practice_release_capture = true; }
  }
  const bool panel_visible = (state.open || state.closing) && state.fill_window && !phob_native_open();
  const bool practice_capture = state.practice_open || state.practice_release_capture;
  host::window_input_capture(state.open || practice_capture || replay_bar::wants_cursor());
  state.intervals[state.cursor++ % state.intervals.size()] = ImGui::GetIO().DeltaTime*1000.f;
  bool changed = false;
  // The settings window stays current: a change the game saved to the file (Chat, a controller
  // slot) shows here. The control being edited keeps what the player is typing or dragging.
  bool reloaded = false;
  if (panel_visible && state.fill_window && !state.closing && state.rebind_action < 0 && !phob_native_open()) {
    static double next_reload = 0.0;
    const double now = ImGui::GetTime();
    const auto& editing = settings_dialog_editing();
    if (now >= next_reload && !editing.other) {
      next_reload = now + 0.5;
      if (const size_t taken = settings_store::reload_window(options, editing.keys)) {
        host::log("settings: took %zu changed setting(s) from the settings file", taken);
        reloaded = true;
      }
    }
  }
  if (panel_visible) {
    SettingsPageContext page{state, options, changed};
    page.refresh = reloaded;
    settings_draw_dialog(page);
    if (changed) state.dirty = true;
  }
  const bool practice_was_open = state.practice_open;
  if (!state.fill_window)
    draw_native_practice(state, options, practice, pad, have_pad);
  if (!state.fill_window && replay_control::active())
    draw_replay_practice(options, pad, have_pad);
  // A watcher's window that opened after the match began: while it catches up (not drawn), a plain
  // card; the match appears as it is now, never as a fast-forward.
  if (replay_control::catching_up()) {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(0, 0), screen, IM_COL32(8, 10, 16, 255));
    const char* line = "Joining the match live...";
    const ImVec2 size = ImGui::CalcTextSize(line);
    dl->AddText(ImVec2((screen.x - size.x) * 0.5f, (screen.y - size.y) * 0.5f), IM_COL32(230, 232, 240, 255), line);
  }
  if (practice_was_open && !state.practice_open) state.practice_release_capture = true;
  // Test hook for screenshots: MELEE_TEST_OVERLAY=1 shows the controller overlay with its values.
  static const bool test_overlay = host::test_env::getenv("MELEE_TEST_OVERLAY") != nullptr;
  if (test_overlay) { options.input_overlay = true; options.input_overlay_values = true; if (const char* k = host::test_env::getenv("MELEE_TEST_KNOB")) options.input_overlay_stick = std::atoi(k); }
  if (options.input_overlay && (!state.fill_window || state.place_overlay || test_overlay) && !gx::clean_replay_active()) {
    const int mask = options.input_overlay_ports ? options.input_overlay_ports : 1;
    const bool lone = (mask & (mask - 1)) == 0;   // exactly one port selected
    int row = 0;
    // Draw with the 0.6.61 style and font; restore the menu style afterwards.
    ImGuiStyle& live_style = ImGui::GetStyle();
    const ImGuiStyle menu_style = live_style;
    live_style = g_input_overlay_style;
    if (g_settings_old_font) ImGui::PushFont(settings_old_font());
    bool overlay_moved = false;
    for (int i = 0; i < 4; ++i)
      if (mask & (1 << i)) draw_input_overlay(i, row++, lone, state.place_overlay, options.input_overlay_hide_border, options.input_overlay_values,
                                              options.input_overlay_stick, options.input_overlay_rect, &overlay_moved);
    if (overlay_moved) state.dirty = true;
    if (g_settings_old_font) ImGui::PopFont();
    live_style = menu_style;
  }
  state.closing |= state.fill_window && !state.open;
  if (state.closing) state.open = true;
  // Save after a control is released. A busy file stays pending for a later frame.
  const double save_time = ImGui::GetTime();
  if ((state.dirty || state.automatic_save) && save_time >= state.retry_save_at &&
      (state.closing || (!ImGui::IsAnyItemActive() &&
          !(state.place_overlay && ImGui::IsMouseDown(ImGuiMouseButton_Left))))) {
    if (settings_store::write(options, state.automatic_save)) {
      state.dirty = state.automatic_save = false;
      state.retry_save_at = 0.0;
    } else {
      state.retry_save_at = save_time + 0.25;
    }
  }
  if (state.closing && !state.dirty) g_close_requested.store(true, std::memory_order_relaxed);
  // Below here is what only makes sense with a match behind it: the frame time graph, which in the
  // standalone settings window would report that window's own frame rate. The notices the game
  // window used to show over the game go to the log instead (log_game_notices).
  // The controller display above is deliberately left on: it shows live pad input, which is exactly
  // what someone checking their bindings in this window wants to see.
  // Skipped as a block, never by returning: ImGui::Render() is below, and a frame that leaves this
  // function without it hands the renderer draw data that was never built, which is an access
  // violation on the next present. 0.3.2 shipped exactly that as an early return here and crashed
  // the launcher's settings window.
  if (!state.fill_window) {
    const auto renderer = state.running_vulkan ? RenderApi::Vulkan :
        state.running_d3d11 ? RenderApi::D3D11 : RenderApi::D3D12;
    settings_runtime::publish_graphics(renderer);
    const bool clean_replay = gx::clean_replay_active();
    log_game_notices();
    // The plain readouts: frame rate and, while online, the ping. Small, top left, no window
    // chrome, the way a Dolphin OSD line looks, and separate from the performance graph.
    gx::set_latency_test(options.latency_test);
    if (const int fill = gx::presented_test_fill(); fill >= 0) {
      const ImVec2 size = ImGui::GetIO().DisplaySize;
      const ImU32 color = fill ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 255);
      ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), size, color);
    }
    // Drawn as lines of text like Dolphin's: the frame rate, and the ping on the line under it.
    // The performance graph opens below them; if it is dragged over them, they move below it.
    static ImVec2 perf_min(0, 0), perf_max(0, 0);   // the graph's rectangle last frame, if shown
    // Test hook for screenshots: MELEE_TEST_READOUT=1 shows both lines and the graph.
    static const bool test_readout = host::test_env::getenv("MELEE_TEST_READOUT") != nullptr;
    if (test_readout) { options.show_fps = true; options.show_ping = true; options.performance_overlay = true; }
    const bool ping_line = options.show_ping && (slippi::online::is_online_match() || test_readout);
    if (!ping_line || clean_replay) state.readout_ping_at = -1.0;
    const float line_h = ImGui::GetTextLineHeight() + 2.0f;
    const float readout_h = 8.0f + line_h * 3;       // room for every line, so the graph never moves
    float vram_used = 0, vram_total = 0;
    const bool vram_line = options.show_vram && vram_usage(&vram_used, &vram_total);
    if ((options.show_fps || ping_line || vram_line) && !clean_replay) {
      char lines[3][40];
      int n = 0;
      if (options.show_fps) {
        // Frames shown, and the game's own rate when it falls short of 60 (the frames shown can be many
        // more than the game steps: a high count over a slow game looked fine while it played badly).
        const double game_hz = host::game_rate();
        if (game_hz > 20.0 && game_hz < 57.0)
          std::snprintf(lines[n++], sizeof lines[0], "FPS: %.0f (game %.0f Hz)", ImGui::GetIO().Framerate, game_hz);
        else
          std::snprintf(lines[n++], sizeof lines[0], "FPS: %.0f", ImGui::GetIO().Framerate);
      }
      if (ping_line) {
        // Hold Teams' per-port readings and the singles reading together.
        const double now = ImGui::GetTime();
        const size_t remote_count = slippi::online::remote_ping_count();
        if (options.live_ping || state.readout_ping_at < 0.0 || now - state.readout_ping_at >= 1.0 ||
            now < state.readout_ping_at || state.readout_remote_pings.size() != remote_count) {
          state.readout_remote_pings = slippi::online::remote_pings_ms();
          state.readout_ping = slippi::online::ping_ms();
          state.readout_ping_at = now;
        }
        const auto& pings = state.readout_remote_pings;
        if (pings.size() > 1) {
          int used = std::snprintf(lines[n], sizeof lines[0], "Ping:");
          for (size_t i = 0; i < pings.size() && used > 0 && used < (int)sizeof lines[0]; ++i)
            used += std::snprintf(lines[n] + used, sizeof lines[0] - used, i ? " | %d" : " %d", pings[i]);
          if (used > 0 && used < (int)sizeof lines[0]) std::snprintf(lines[n] + used, sizeof lines[0] - used, " ms");
          ++n;
        } else {
          std::snprintf(lines[n++], sizeof lines[0], "Ping: %d ms", state.readout_ping);
        }
      }
      if (vram_line) std::snprintf(lines[n++], sizeof lines[0], "VRAM: %.1f / %.1f GB", vram_used, vram_total);
      const OverlayBounds bounds = overlay_bounds();
      ImVec2 at(bounds.left + 10, bounds.top + 8);
      float wide = 0;
      for (int i = 0; i < n; ++i) wide = std::max(wide, ImGui::CalcTextSize(lines[i]).x);
      const bool graph_there = options.performance_overlay && perf_max.x > perf_min.x &&
                               at.x < perf_max.x && at.x + wide > perf_min.x && at.y < perf_max.y && at.y + line_h * n > perf_min.y;
      if (graph_there) at.y = perf_max.y + 6;
      ImDrawList* fg = ImGui::GetForegroundDrawList();
      for (int i = 0; i < n; ++i) {
        const ImVec2 p(at.x, at.y + line_h * i);
        fg->AddText(ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 200), lines[i]);
        fg->AddText(p, IM_COL32(0, 255, 255, 255), lines[i]);
      }
    }
    if (options.performance_overlay && !clean_replay) {
      // Draggable, and resizable by its bottom-right corner (drag it smaller if it is in the way);
      // NoTitleBar keeps it out of the way otherwise. Opens under the FPS and ping lines.
      const OverlayBounds bounds = overlay_bounds();
      ImGui::SetNextWindowPos(ImVec2(bounds.left + 12, bounds.top + ((options.show_fps || options.show_ping) ? 8.0f + readout_h : 12.0f)), ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowSize(ImVec2(266, 0), ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowSizeConstraints(ImVec2(120, 40), ImVec2(FLT_MAX, FLT_MAX));
      ImGui::SetNextWindowBgAlpha(0.75f);
      ImGui::Begin("Performance", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
      clamp_overlay_window();
      const float plot_w = ImGui::GetContentRegionAvail().x;
      ImGui::Text("%.0f presentations/s | %.2f ms", ImGui::GetIO().Framerate, 1000.f/std::max(1.f, ImGui::GetIO().Framerate));
      ImGui::PlotLines("##frametimes", state.intervals.data(), (int)state.intervals.size(), state.cursor % state.intervals.size(), nullptr, 0, 33.4f, ImVec2(plot_w, 60));
      perf_min = ImGui::GetWindowPos();
      perf_max = ImVec2(perf_min.x + ImGui::GetWindowSize().x, perf_min.y + ImGui::GetWindowSize().y);
      ImGui::End();
    } else {
      perf_min = perf_max = ImVec2(0, 0);
    }
  }
  // Same rule as at the top of the frame.
  host::window_input_capture(state.open || practice_capture || state.practice_release_capture ||
                             replay_bar::wants_cursor());
  // Open/close actions above also apply to this frame's resulting state. The
  // neutral-release capture still prevents a closing A/B/Start reaching Melee.
  settings_input::navigation(ImGui::GetIO(), state.open || state.practice_open || state.fill_window);
  if (!state.fill_window && options.show_player_nicknames)
    draw_player_nicknames();
  if (!state.fill_window) draw_combo_counter();
  if (!state.fill_window) draw_community_code_overlays();
  {
    static bool logged_open = false;
    static int logged_page = -1;
    if (state.open && !logged_open)
      host::log("settings: window opened (port %d, page %s)", state.settings_controller_port + 1,
                settings_page_name(state.active_tab));
    if (state.open && state.active_tab != logged_page)
      host::log("settings: page %s", settings_page_name(state.active_tab));
    if (state.open && state.page_navigation.active)
      if (const char* label = state.page_navigation.changed_focus())
        host::log("settings: focus %s", label);
    if (!state.open && logged_open) host::log("settings: window closed");
    logged_open = state.open;
    logged_page = state.open ? state.active_tab : -1;
    if (!state.open || !state.page_navigation.active) state.page_navigation.leave();
  }
  if (g_ui_diag) {
    // One line per change, so a report of "the menu jumped" can be read back from the log.
    static int last_open = -1, last_tab = -1;
    if (last_open != (int)state.open || last_tab != state.active_tab) {
      host::log("ui diag: open %d tab %d", (int)state.open, state.active_tab);
      last_open = state.open;
      last_tab = state.active_tab;
    }
  }
  const ImGuiIO& diag_io = ImGui::GetIO();
  if (g_ui_diag && (diag_io.MouseClicked[0] || diag_io.MouseReleased[0]))
      host::log("ui diag: mouse %s at %.0f,%.0f hovered id %08X active id %08X nav id %08X",
                diag_io.MouseClicked[0] ? "down" : "up", diag_io.MousePos.x, diag_io.MousePos.y,
                ImGui::GetHoveredID(), ImGui::GetActiveID(), ImGui::GetFocusID());
  if (test_nav_step >= 0) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImGuiWindow* w = g.NavWindow;
    host::log("panel nav: step %d nav id %08X active %08X window %s rect y %.0f..%.0f scroll %.0f/%.0f", test_nav_step,
              g.NavId, g.ActiveId, w ? w->Name : "-", w ? w->NavRectRel[0].Min.y : 0.f, w ? w->NavRectRel[0].Max.y : 0.f,
              w ? w->Scroll.y : 0.f, w ? w->ScrollMax.y : 0.f);
  }
  ImGui::Render();
#ifdef _WIN32
  host::window_set_text_input_active(ImGui::GetCurrentContext()->PlatformImeData.WantTextInput);
#endif
  return changed;
}

#ifdef _WIN32
void PcSettingsUI::draw(ID3D12GraphicsCommandList* list) {
  // A newly rebuilt panel has not run a frame yet.
  ImDrawData* data = ImGui::GetCurrentContext() ? ImGui::GetDrawData() : nullptr;
  if (!data) return;
  ID3D12DescriptorHeap* heap = impl_->heap.Get(); list->SetDescriptorHeaps(1, &heap);
  ImGui_ImplDX12_RenderDrawData(data, list);
}

#endif
}
