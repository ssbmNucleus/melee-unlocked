// Desktop styling and shared widgets for the controller tools and Practice menu.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_log.h"
#include "pc_settings_internal.h"
#ifdef _WIN32
#include <dwmapi.h>
#elif defined(MU_SETTINGS_DESKTOP)
#include <fontconfig/fontconfig.h>
#include <gio/gio.h>
#endif

namespace gx {
namespace {
struct DesktopColors {
  bool dark = false;
  ImVec4 accent{0.13f, 0.40f, 0.70f, 1.0f};
};

#ifdef MU_SETTINGS_DESKTOP
std::string desktop_preference(const char* key) {
  auto* source = g_settings_schema_source_get_default();
  if (!source) return {};
  auto* schema = g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", TRUE);
  if (!schema) return {};
  std::string result;
  if (g_settings_schema_has_key(schema, key)) {
    auto* settings = g_settings_new_full(schema, nullptr, nullptr);
    gchar* value = g_settings_get_string(settings, key);
    result = value;
    g_free(value);
    g_object_unref(settings);
  }
  g_settings_schema_unref(schema);
  return result;
}

void read_portal_colors(DesktopColors& colors) {
  auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  if (!bus) return;
  const char* namespaces[] = {"org.freedesktop.appearance", nullptr};
  auto* response = g_dbus_connection_call_sync(bus, "org.freedesktop.portal.Desktop",
      "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Settings", "ReadAll",
      g_variant_new("(^as)", namespaces), G_VARIANT_TYPE("(a{sa{sv}})"),
      G_DBUS_CALL_FLAGS_NONE, 200, nullptr, nullptr);
  g_object_unref(bus);
  if (!response) return;
  auto* all = g_variant_get_child_value(response, 0);
  auto* appearance = g_variant_lookup_value(all, namespaces[0], G_VARIANT_TYPE_VARDICT);
  if (appearance) {
    guint32 scheme = 0;
    if (g_variant_lookup(appearance, "color-scheme", "u", &scheme) && (scheme == 1 || scheme == 2))
      colors.dark = scheme == 1;
    double r = 0, g = 0, b = 0;
    const auto valid = [](double c) { return c >= 0 && c <= 1; };
    if (g_variant_lookup(appearance, "accent-color", "(ddd)", &r, &g, &b) && valid(r) && valid(g) && valid(b))
      colors.accent = ImVec4(float(r), float(g), float(b), 1.0f);
    g_variant_unref(appearance);
  }
  g_variant_unref(all);
  g_variant_unref(response);
}
#endif

DesktopColors desktop_colors() {
  DesktopColors result;
#ifdef _WIN32
  DWORD light = 1, size = sizeof(light);
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
  result.dark = light == 0;
  DWORD color = 0;
  BOOL opaque = FALSE;
  if (SUCCEEDED(DwmGetColorizationColor(&color, &opaque)))
    result.accent = ImVec4(float((color >> 16) & 255) / 255, float((color >> 8) & 255) / 255,
                           float(color & 255) / 255, 1);
#elif defined(MU_SETTINGS_DESKTOP)
  const auto scheme = desktop_preference("color-scheme");
  std::string theme = desktop_preference("gtk-theme");
  if (const char* gtk = std::getenv("GTK_THEME")) theme = gtk;
  for (char& ch : theme) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  result.dark = scheme == "prefer-dark" || (scheme != "prefer-light" && theme.find("dark") != std::string::npos);
  static constexpr struct { const char* name; ImU32 color; } accents[] = {
    {"blue", IM_COL32(53, 132, 228, 255)}, {"teal", IM_COL32(33, 144, 164, 255)},
    {"green", IM_COL32(58, 148, 74, 255)}, {"yellow", IM_COL32(195, 142, 19, 255)},
    {"orange", IM_COL32(237, 91, 0, 255)}, {"red", IM_COL32(230, 45, 56, 255)},
    {"pink", IM_COL32(212, 80, 121, 255)}, {"purple", IM_COL32(145, 65, 172, 255)},
    {"slate", IM_COL32(111, 131, 150, 255)},
  };
  const auto accent = desktop_preference("accent-color");
  for (const auto& entry : accents)
    if (accent == entry.name) result.accent = ImGui::ColorConvertU32ToFloat4(entry.color);
  read_portal_colors(result);
#endif
  if (const char* test = host::test_env::getenv("MELEE_TEST_SETTINGS_THEME"))
    result.dark = std::strcmp(test, "dark") == 0;
  return result;
}
}  // namespace

ImFont* g_settings_heading_font = nullptr;
ImFont* g_settings_body_font = nullptr;
ImFont* g_settings_old_font = nullptr;
ImFont* g_settings_old_vector_font = nullptr;

ImFont* settings_old_font() {
  return g_frame_ui_scale.load(std::memory_order_relaxed) > 1.0f && g_settings_old_vector_font ?
      g_settings_old_vector_font : g_settings_old_font;
}
ImFont* settings_heading_font() { return g_settings_heading_font ? g_settings_heading_font : ImGui::GetFont(); }

void settings_desktop_font(ImGuiIO& io) {
  std::string path;
  float pixels = 16.0f;
#ifdef _WIN32
  wchar_t windows[MAX_PATH]{};
  if (GetWindowsDirectoryW(windows, MAX_PATH))
    path = (std::filesystem::path(windows) / L"Fonts" / L"segoeui.ttf").u8string();
#elif defined(__APPLE__)
  path = "/System/Library/Fonts/Helvetica.ttc";
#elif defined(MU_SETTINGS_DESKTOP)
  const auto preference = desktop_preference("font-name");
  if (auto* request = FcNameParse(reinterpret_cast<const FcChar8*>("sans-serif"))) {
    if (const auto space = preference.find_last_of(' '); space != std::string::npos) {
      const auto family = preference.substr(0, space);
      FcPatternDel(request, FC_FAMILY);
      FcPatternAddString(request, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
      const double points = std::atof(preference.c_str() + space + 1);
      if (points >= 8.0 && points <= 30.0) pixels = float(points * 96.0 / 72.0);
    }
    FcConfigSubstitute(nullptr, request, FcMatchPattern);
    FcDefaultSubstitute(request);
    FcResult result;
    if (auto* match = FcFontMatch(nullptr, request, &result)) {
      FcChar8* file = nullptr;
      if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) path = reinterpret_cast<const char*>(file);
      FcPatternDestroy(match);
    }
    FcPatternDestroy(request);
  }
#endif
  std::error_code error;
  if (!path.empty() && std::filesystem::is_regular_file(std::filesystem::u8path(path), error))
    io.FontDefault = io.Fonts->AddFontFromFileTTF(path.c_str(), pixels);
  if (!io.FontDefault) {
    ImFontConfig font;
    font.SizePixels = pixels;
    io.FontDefault = io.Fonts->AddFontDefaultVector(&font);
  }
}

void settings_desktop_style(void* window) {
  const auto desktop = desktop_colors();
  const bool dark = desktop.dark;
#ifdef _WIN32
  const BOOL use_dark = dark;
  DwmSetWindowAttribute(static_cast<HWND>(window), 20, &use_dark, sizeof use_dark);
#else
  (void)window;
#endif
  if (dark) ImGui::StyleColorsDark();
  else ImGui::StyleColorsLight();
  auto& style = ImGui::GetStyle();
  style.WindowPadding = {12, 10};
  style.ChildBorderSize = 1;
  style.FrameBorderSize = 1;
  style.TabBorderSize = 1;
  style.FramePadding = {6, 2};
  style.ItemSpacing = {8, 4};
  style.SeparatorTextPadding = {5, 2};
  style.WindowRounding = 0;
  style.ChildRounding = 3;
  style.FrameRounding = 3;
  style.TabRounding = 3;
  style.PopupRounding = 3;
  style.ScrollbarSize = 13;

  const auto gray = [](float value) { return ImVec4(value, value, value, 1); };
  const auto tint = [&](float value, float amount) {
    return ImVec4(value + (desktop.accent.x - value) * amount, value + (desktop.accent.y - value) * amount,
                  value + (desktop.accent.z - value) * amount, 1);
  };
  auto* c = style.Colors;
  c[ImGuiCol_Text] = gray(dark ? .94f : .10f);
  c[ImGuiCol_TextDisabled] = gray(dark ? .65f : .42f);
  c[ImGuiCol_WindowBg] = gray(dark ? .145f : .94f);
  c[ImGuiCol_ChildBg] = gray(dark ? .165f : .965f);
  c[ImGuiCol_PopupBg] = gray(dark ? .19f : .985f);
  c[ImGuiCol_Separator] = gray(dark ? .36f : .70f);
  c[ImGuiCol_Border] = gray(dark ? .49f : .70f);
  c[ImGuiCol_FrameBg] = gray(dark ? .235f : 1.f);
  c[ImGuiCol_Button] = c[ImGuiCol_Tab] = gray(dark ? .25f : .90f);
  c[ImGuiCol_TabDimmed] = c[ImGuiCol_Tab];
  c[ImGuiCol_TabSelected] = c[ImGuiCol_TabDimmedSelected] = c[ImGuiCol_ChildBg];
  c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = c[ImGuiCol_TabSelectedOverline] =
      c[ImGuiCol_TabDimmedSelectedOverline] = c[ImGuiCol_NavCursor] = tint(dark ? .95f : .10f, .80f);
  c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonHovered] = c[ImGuiCol_HeaderHovered] = c[ImGuiCol_TabHovered] =
      tint(dark ? .24f : .95f, .19f);
  c[ImGuiCol_Header] = c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ButtonActive] = c[ImGuiCol_HeaderActive] =
      tint(dark ? .26f : .95f, .33f);
  c[ImGuiCol_SliderGrabActive] = c[ImGuiCol_CheckMark];
  c[ImGuiCol_TextSelectedBg] = tint(dark ? .26f : .91f, .39f);
}

void settings_hint(const char* format, ...) {
  va_list args;
  va_start(args, format);
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabledV(format, args);
  ImGui::PopTextWrapPos();
  va_end(args);
}

void settings_tip(const char* format, ...) {
  char text[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof text, format, args);
  va_end(args);
  settings_help(text);
}

bool settings_widgets::Checkbox(const char* label, bool* value) {
  settings_page::focus_named(label);
  if (!settings_fills_window()) {
    if (settings_page::observer) settings_page::observer->label(ImGui::GetID(label), label);
    return ImGui::Checkbox(label, value);
  }
  // A 13 pixel box, as a desktop dialog draws it, with its caption beside it. The caption wraps
  // when the row is narrow, and the whole row is the click target.
  auto* window = ImGui::GetCurrentWindow();
  if (window->SkipItems) return false;
  const auto& style = ImGui::GetStyle();
  const ImGuiID id = window->GetID(label);
  const char* end = ImGui::FindRenderedTextEnd(label);
  const ImVec2 pos = window->DC.CursorPos;
  constexpr float box = 13.0f;
  const float gap = style.ItemInnerSpacing.x + 1.0f;
  const float frame = ImGui::GetFrameHeight();
  const float wrap = std::max(1.0f, ImGui::GetContentRegionAvail().x - box - gap);
  const ImVec2 text = ImGui::CalcTextSize(label, end, false, wrap);
  const ImRect row(pos, {pos.x + box + gap + text.x, pos.y + std::max(frame, text.y + 2 * style.FramePadding.y)});
  ImGui::ItemSize(row, style.FramePadding.y);
  if (!ImGui::ItemAdd(row, id)) return false;
  if (settings_page::observer) settings_page::observer->label(id, label);
  bool hovered = false, held = false;
  const bool pressed = ImGui::ButtonBehavior(row, id, &hovered, &held);
  if (pressed) {
    *value = !*value;
    ImGui::MarkItemEdited(id);
  }
  ImGui::RenderNavCursor(row, id);
  const ImVec2 min{pos.x, pos.y + std::floor((frame - box) * 0.5f)};
  const ImVec2 max{min.x + box, min.y + box};
  window->DrawList->AddRectFilled(min, max, ImGui::GetColorU32(held && hovered ? ImGuiCol_FrameBgActive :
      hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 2.0f);
  window->DrawList->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_Border), 2.0f);
  if (*value) ImGui::RenderCheckMark(window->DrawList, {min.x + 2.5f, min.y + 2.5f}, ImGui::GetColorU32(ImGuiCol_CheckMark), box - 5.0f);
  ImGui::RenderTextWrapped({pos.x + box + gap, pos.y + style.FramePadding.y}, label, end, wrap);
  return pressed;
}

bool settings_toggle(const char* label, bool* value) { return settings_widgets::Checkbox(label, value); }

bool settings_begin_combo(const char* label, const char* preview) {
  if (!settings_fills_window()) return settings_widgets::BeginCombo(label, preview);
  auto* window = ImGui::GetCurrentWindow();
  const auto min = ImGui::GetCursorScreenPos();
  const ImVec2 max{min.x + ImGui::CalcItemWidth(), min.y + ImGui::GetFrameHeight()};
  const auto text = ImGui::GetColorU32(ImGuiCol_Text);
  const auto padding = ImGui::GetStyle().FramePadding;
  const bool open = settings_widgets::BeginCombo(label, nullptr, ImGuiComboFlags_NoArrowButton);
  if (!window->SkipItems && window->ClipRect.Overlaps(ImRect(min, max))) {
    auto* draw = window->DrawList;
    const float x = max.x - 10.0f, y = (min.y + max.y) * 0.5f;
    const ImVec4 clip{min.x, min.y, x - 7.0f, max.y};
    draw->AddText(nullptr, 0.0f, {min.x + padding.x, min.y + padding.y}, text, preview, nullptr, 0.0f, &clip);
    draw->AddLine({x - 3, y - 1}, {x, y + 2}, text, 1.25f);
    draw->AddLine({x, y + 2}, {x + 3, y - 1}, text, 1.25f);
  }
  return open;
}
void settings_end_combo() { ImGui::EndCombo(); }
bool settings_slider(const char* label, int* value, int low, int high, const char* format, ImGuiSliderFlags flags) {
  ImGui::SetNextItemWidth(std::min(150.0f, ImGui::GetContentRegionAvail().x));
  return settings_widgets::SliderInt(label, value, low, high, format, flags);
}

bool gecko_add_code_button(SettingsState& state) {
  static char name[64]{}, body[32768]{};
  static std::string error;
  if (settings_widgets::Button("Add Gecko code...")) {
    name[0] = body[0] = '\0';
    error.clear();
    ImGui::OpenPopup("Add Gecko code");
  }
  settings_help("Paste a code, or put a GeckoCodes.ini file next to port-settings.ini.");
  if (!ImGui::BeginPopup("Add Gecko code")) return false;
  ImGui::TextUnformatted("Name");
  ImGui::SetNextItemWidth(300);
  if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
  settings_widgets::InputText("##gecko_name", name, sizeof name);
  ImGui::TextUnformatted("Paste one pair of hexadecimal words per line.");
  ImGui::TextUnformatted("A $Name line in the code supplies its name.");
  const float width = std::min(480.0f, ImGui::GetIO().DisplaySize.x - 36.0f);
  settings_widgets::InputTextMultiline("##gecko_body", body, sizeof body, ImVec2(width, 165));
  bool added = false;
  if (settings_widgets::Button("Add") || (state.closing && (name[0] || body[0]))) {
    error = user_gecko::add(name, body);
    if (error.empty()) {
      added = user_gecko::save(&error);
      if (added) ImGui::CloseCurrentPopup();
      else {
        user_gecko::codes().pop_back();
        host::log("settings: %s", error.c_str());
      }
    }
    if (!added && state.closing) {
      state.open = true;
      state.closing = false;
    }
  }
  ImGui::SameLine();
  if (settings_widgets::Button("Cancel")) ImGui::CloseCurrentPopup();
  if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
  ImGui::EndPopup();
  return added;
}
}  // namespace gx
