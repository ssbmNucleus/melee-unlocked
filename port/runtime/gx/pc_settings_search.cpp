// The standalone settings dialog and its registry-driven search.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "pc_settings_internal.h"
#include "settings_view.h"
#include <cctype>

namespace gx {
namespace {
using Json = nlohmann::ordered_json;
using settings_view::Placement;
constexpr const char* kTabs[] = {"Video", "Audio", "Game", "Controls", "Overlays", "", "Gecko Codes"};
constexpr int kGeckoTab = 6;

std::string hovered_help, focused_help;
// The pointer has moved since the last key or controller button: only then does hover choose the
// description. Keyboard and controller focus choose it otherwise.
bool pointer_help = true;
// The pointer has moved since the last key or controller button (a click does not count): only
// then does the Description keep its text while the pointer is on it.
bool pointer_since_key = true;
SettingsEditing editing;

// Only rows writable from main Options > Codes (mu_online_options.c). Online Options
// and human name plates aren't always available. Keep one search hint per moved row.
const char* codes_path(std::string_view id) {
  if (id == "autolcancel") return "Page 1 > Auto L-cancel";
  if (id == "lcancel_flash_mode") return "Page 1 > L-cancel Flash";
  if (id == "hitbox_id_order") return "Page 1 > Hitbox Priority Order";
  if (id == "hitbox_angles") return "Page 1 > Hitbox Angles";
  if (id == "hitbox_id_colors") return "Page 1 > Hitbox ID Colors";
  if (id == "hud_fade") return "Page 2 > HUD Transparency";
  if (id == "center_2p_hud") return "Page 2 > Center 2P HUD";
  if (id == "noscreenshake") return "Page 2 > No Screen Shake";
  return nullptr;
}

// Presentation only. New rows and alternate placements stay in Advanced until chosen here.
bool basic_setting(std::string_view id) {
  static constexpr std::string_view ids[] = {
    "fullscreen", "aspect_ratio", "truewscustomw", "truewscustomh", "window", "scale", "crt_filter",
    "borderart", "borderedge", "open_borders_folder", "videobackgrounds", "open_video_backgrounds",
    "music", "music_muted", "volume", "audio_device",
    "gamelanguage", "unlock_all", "zelda_as_sheik", "results_screen", "onlinedelay",
    "quickchat", "directpause",
    "rumble2", "controller_devices",
    "clean_replays", "playernicknames", "showfps", "showping",
  };
  return std::find(std::begin(ids), std::end(ids), id) != std::end(ids);
}

}  // namespace

namespace settings_view {
// The view belongs to this settings file, but isn't a game option or an INI key.
bool load_advanced(const std::string& settings_path) {
  return std::ifstream(std::filesystem::u8path(settings_path + ".advanced")).get() == '1';
}

bool save_advanced(const std::string& settings_path, bool advanced) {
  std::ofstream out(std::filesystem::u8path(settings_path + ".advanced"));
  out.put(advanced ? '1' : '0');
  out.close();
  return out.good();
}

bool Placement::matches(const std::string& query) const {
  const auto& label = (*entry)["label"].get_ref<const std::string&>();
  if (codes_path) return settings_search::matches(query, label + " " + codes_path);
  const auto keywords = (*entry)["id"] == "backend" ? " Vulkan Direct3D OpenGL" : "";
  return settings_search::matches(query, label + " " + group + " " + tab + keywords);
}

std::vector<Placement> placements(const Json& description) {
  std::vector<Placement> rows;
  for (const char* section : {"settings", "actions"}) {
    for (const auto& entry : description[section]) {
      const bool action = std::strcmp(section, "actions") == 0;
      const auto& id = entry["id"].get_ref<const std::string&>();
      const char* path = codes_path(id);
      const auto add = [&](const Json& at) {
        const bool basic = &at == &entry && basic_setting(id);
        rows.push_back({&entry, action, basic, at["tab"].get<std::string>(),
                        at["group"].get<std::string>(), at["order"].get<int>(), path});
      };
      add(entry);
      if (!path && entry.contains("also_in"))
        for (const auto& at : entry["also_in"]) add(at);
    }
  }
  std::stable_sort(rows.begin(), rows.end(), [](const Placement& a, const Placement& b) { return a.order < b.order; });
  return rows;
}
}  // namespace settings_view

namespace {
// A form row as in Dolphin's dialogs: the group's captions in one column as wide as its longest,
// each control right after it. A caption that cannot fit beside its control goes above it.
void field_label(const std::string& label, float label_column, float field_width, bool extra_button) {
  const float width = ImGui::GetContentRegionAvail().x;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float button = extra_button ? ImGui::CalcTextSize("Custom value...").x +
      2 * ImGui::GetStyle().FramePadding.x + spacing : 0.0f;
  const float text = ImGui::CalcTextSize(label.c_str()).x;
  const float column = std::min(std::max(label_column, text), width - field_width - button - spacing);
  if (column > 0 && text <= column) {
    const float start = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label.c_str());
    ImGui::SameLine(start + column + spacing);
  } else {
    ImGui::TextWrapped("%s", label.c_str());
  }
  ImGui::SetNextItemWidth(std::max(1.0f, std::min(field_width, ImGui::GetContentRegionAvail().x - button)));
}

// A drop-down list is as wide as its longest choice, so no value is cut off; number fields are
// compact, like Dolphin's spin boxes.
float field_width(const Json& row) {
  const auto& type = row["type"].get_ref<const std::string&>();
  if (type == "number") return 90.0f;
  if (type != "choice" && type != "path") return 168.0f;
  float widest = 0.0f;
  for (const auto& option : row["choices"])
    if (!option.value("hidden", false))
      widest = std::max(widest, ImGui::CalcTextSize(option["label"].get_ref<const std::string&>().c_str()).x);
  return std::clamp(widest + 2 * ImGui::GetStyle().FramePadding.x + 22.0f, 110.0f, 420.0f);
}

std::string edit_help(const Json& row) {
  auto text = row.value("help", std::string{});
  if (row.contains("reason")) {
    if (!text.empty()) text += " ";
    text += row["reason"].get<std::string>();
  }
  if (row.value("applies", std::string{}) == "next_launch") text += " Applies the next time the game starts.";
  return text;
}

bool choice(const Json& row, Json& value, const std::string& help) {
  const auto& choices = row["choices"];
  std::string selected = value.is_string() ? value.get<std::string>() : value.dump();
  for (const auto& option : choices)
    if (option["value"] == value) selected = option["label"].get<std::string>();

  bool changed = false;
  const bool open = settings_begin_combo("##value", selected.c_str());
  settings_page::label_item(row["label"].get_ref<const std::string&>().c_str());
  settings_help(help.c_str());
  if (open) {
    static char filter[128]{};
    if (ImGui::IsWindowAppearing()) filter[0] = '\0';
    const bool searchable = choices.size() > 20 || row.value("type", std::string{}) == "path";
    if (searchable) ImGui::InputTextWithHint("##filter", "Filter choices", filter, sizeof filter);
    for (const auto& option : choices) {
      if (option.value("hidden", false)) continue;
      const auto label = option["label"].get<std::string>();
      if (searchable && filter[0] && !settings_search::matches(filter, label)) continue;
      const bool unavailable = !option.value("available", true) || option.value("read_only", false);
      ImGui::PushID(option["value"].dump().c_str());
      if (ImGui::Selectable(label.c_str(), option["value"] == value, unavailable ? ImGuiSelectableFlags_Disabled : 0)) {
        value = option["value"];
        changed = true;
      }
      settings_help(option.value("reason", help).c_str());
      if (option["value"] == value && !unavailable) ImGui::SetItemDefaultFocus();
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  return changed;
}

struct CustomValue {
  char input[64]{};
  bool edited = false;
  std::string note;   // a folder row: why the folder dialog could not open
};

// A folder row (`picker: "folder"`): the folder, or the default's name, with Browse (the desktop's
// folder dialog) and Use default beside it, and under them why the saved folder is not used.
bool folder_control(const Json& row, Json& value, CustomValue& custom, bool focus, float label_column,
                    const std::string& help) {
  const auto& label = row["label"].get_ref<const std::string&>();
  const std::string folder = value.get<std::string>();
  const auto& style = ImGui::GetStyle();
  const float buttons = ImGui::CalcTextSize("Browse...").x + ImGui::CalcTextSize("Use default").x +
      4 * style.FramePadding.x + 2 * style.ItemSpacing.x;
  // The caption stays beside a field of at least kMinField; the field takes the row up to kMaxField.
  constexpr float kMinField = 160.0f, kMaxField = 520.0f;
  field_label(label, label_column, kMinField + buttons, false);
  ImGui::SetNextItemWidth(std::max(1.0f, std::min(kMaxField, ImGui::GetContentRegionAvail().x - buttons)));
  if (focus) settings_page::focus_next();
  std::string shown = folder.empty() ? row.value("empty_label", std::string("Default")) : folder;
  ImGui::InputText("##value", shown.data(), shown.size() + 1, ImGuiInputTextFlags_ReadOnly);
  settings_page::label_item(label.c_str());
  settings_help(help.c_str());
  bool changed = false;
  ImGui::SameLine();
  if (ImGui::Button("Browse...")) {
    std::string lower = label;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    custom.note.clear();
    if (const auto chosen = settings_choose_folder("Choose a " + lower, custom.note)) {
      if (!chosen->empty() && *chosen != folder) {
        value = *chosen;
        changed = true;
      }
    }
  }
  settings_help(help.c_str());
  ImGui::SameLine();
  ImGui::BeginDisabled(folder.empty());
  if (ImGui::Button("Use default")) {
    value = "";
    changed = true;
  }
  ImGui::EndDisabled();
  settings_help(help.c_str());
  if (!custom.note.empty()) settings_hint("%s", custom.note.c_str());
  else if (row.contains("warning")) settings_hint("%s", row["warning"].get_ref<const std::string&>().c_str());
  return changed;
}

bool edit_control(const Json& row, Json& value, CustomValue& custom, bool focus, SettingsState& state,
                  float label_column) {
  const auto& label = row["label"].get_ref<const std::string&>();
  const auto help = edit_help(row);
  const auto type = row["type"].get<std::string>();
  if (type == "toggle") {
    // A desktop-sized box with its caption beside it; the caption wraps on a narrow row.
    bool checked = value.get<bool>();
    if (focus) settings_page::focus_next();
    const bool changed = settings_widgets::Checkbox((label + "###value").c_str(), &checked);
    settings_help(help.c_str());
    if (changed) value = checked;
    return changed;
  }
  if (type == "path" && row.value("picker", std::string{}) == "folder")
    return folder_control(row, value, custom, focus, label_column, help);
  const bool custom_button = row.contains("custom_range") || row.contains("custom_size");
  field_label(label, label_column, field_width(row), custom_button);
  if (focus) settings_page::focus_next();
  if (type == "choice" || type == "path") {
    const bool changed = choice(row, value, help);
    if (custom_button) {
      bool applied = false;
      ImGui::SameLine();
      if (ImGui::SmallButton("Custom value...")) ImGui::OpenPopup("Custom value");
      settings_help(help.c_str());
      if (ImGui::BeginPopup("Custom value")) {
        if (ImGui::IsWindowAppearing()) {
          const auto text = value.is_string() ? value.get<std::string>() : value.dump();
          std::snprintf(custom.input, sizeof custom.input, "%s", text.c_str());
          custom.edited = false;
        }
        if (row.contains("custom_range")) {
          const auto& range = row["custom_range"];
          ImGui::Text("Enter a value from %d to %d.", range["min"].get<int>(), range["max"].get<int>());
        } else ImGui::TextUnformatted("Enter a width and height, such as 1280x960.");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText("##custom", custom.input, sizeof custom.input, ImGuiInputTextFlags_EnterReturnsTrue);
        custom.edited |= ImGui::IsItemEdited();
        if (ImGui::Button("OK") || enter || (state.closing && custom.edited)) {
          auto input = row.contains("custom_size") ? Json(custom.input) : Json::parse(custom.input, nullptr, false);
          if (input.is_discarded()) {
            ImGui::TextUnformatted("Enter a number within the allowed range.");
            state.closing = false;
            state.open = true;
          } else {
            value = std::move(input);
            applied = true;
            ImGui::CloseCurrentPopup();
          }
        }
        ImGui::EndPopup();
      }
      return changed || applied;
    }
    return changed;
  }
  bool changed = false;
  if (type == "number" || type == "slider") {
    int number = int(std::lround(value.get<double>()));
    const int lo = row["min"].get<int>(), hi = row["max"].get<int>();
    auto format = "%d" + row.value("unit", std::string{});
    if (row.value("unit", std::string{}) == "%") format = "%d%%";
    else if (format.size() > 2) format.insert(2, " ");
    if (row.contains("value_labels"))
      for (const auto& entry : row["value_labels"])
        if (entry["value"] == value) format = entry["label"].get<std::string>();
    if (type == "number") {
      changed = ImGui::InputInt("##value", &number, 0, 0);
    } else {
      changed = ImGui::SliderInt("##value", &number, lo, row.value("display_max", hi), format.c_str(), ImGuiSliderFlags_AlwaysClamp);
    }
    if (changed) value = std::clamp(number, lo, hi);
  } else if (type == "text") {
    std::vector<char> buffer(row["max_bytes"].get<size_t>() + 1, '\0');
    std::snprintf(buffer.data(), buffer.size(), "%s", value.get_ref<const std::string&>().c_str());
    const auto flags = row.value("uppercase", false) ? ImGuiInputTextFlags_CharsUppercase : ImGuiInputTextFlags_None;
    changed = ImGui::InputTextWithHint("##value", row.value("placeholder", "").c_str(), buffer.data(), buffer.size(), flags);
    if (changed) value = buffer.data();
  } else if (type == "color") {
    const bool automatic = value.is_null();
    const bool port_color = value == row.value("port_color", "");
    const auto rgb = automatic || port_color ? 0u : std::strtoul(value.get_ref<const std::string&>().c_str() + 1, nullptr, 16);
    float color[] = {float((rgb >> 16) & 255) / 255, float((rgb >> 8) & 255) / 255, float(rgb & 255) / 255};
    const auto default_label = row.value("empty_label", std::string("Default"));
    // One row: the swatch and its value, the button back to the default, then the presets, which
    // line up from row to row.
    const auto& style = ImGui::GetStyle();
    const float swatch_and_value = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + 76.0f;
    const float presets_x = ImGui::GetCursorPosX() + swatch_and_value + 2 * style.ItemSpacing.x +
        std::max(ImGui::CalcTextSize("Port color").x, ImGui::CalcTextSize(default_label.c_str()).x) + 2 * style.FramePadding.x;
    ImGui::SetNextItemWidth(std::min(swatch_and_value, ImGui::GetContentRegionAvail().x));
    changed = ImGui::ColorEdit3("##value", color, automatic || port_color ? ImGuiColorEditFlags_NoInputs : ImGuiColorEditFlags_DisplayHex);
    settings_page::label_focused_parts(label.c_str());
    settings_help(help.c_str());
    if (automatic || port_color) {
      ImGui::SameLine();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(port_color ? "Port color" : default_label.c_str());
    }
    if (changed) {
      char hex[8];
      std::snprintf(hex, sizeof hex, "#%02X%02X%02X",
                    unsigned(std::lround(color[0] * 255)), unsigned(std::lround(color[1] * 255)), unsigned(std::lround(color[2] * 255)));
      value = hex;
    }
    settings_help(help.c_str());
    if (!automatic && row.value("nullable", false)) {
      ImGui::SameLine();
      if (ImGui::Button(default_label.c_str())) {
        value = nullptr;
        changed = true;
      }
      settings_help(help.c_str());
    }
    if (row.contains("choices")) {
      ImGui::SameLine();
      if (ImGui::GetCursorPosX() < presets_x) ImGui::SameLine(presets_x);
      ImGui::SetNextItemWidth(std::max(1.0f, std::min(130.0f, ImGui::GetContentRegionAvail().x)));
      if (settings_begin_combo("##swatches", "Preset colors")) {
        for (const auto& preset : row["choices"]) {
          if (ImGui::Selectable(preset["label"].get_ref<const std::string&>().c_str(), preset["value"] == value)) {
            value = preset["value"];
            changed = true;
          }
        }
        ImGui::EndCombo();
      }
      settings_help(help.c_str());
    }
  }
  settings_page::label_item(label.c_str());
  settings_help(help.c_str());
  return changed;
}
}  // namespace

const SettingsEditing& settings_dialog_editing() { return editing; }
int settings_page_id(int page) { return page >= 0 && page <= 6 && page != 5 ? page : 0; }
const char* settings_page_name(int page) { return kTabs[settings_page_id(page)]; }

// Feed a hidden window the same ImGui events as a mouse and keyboard. Native
// mouse tracking discards pointer positions posted to a window that is hidden.
void settings_test_input() {
  static const char* path = host::test_env::automated_getenv("MELEE_TEST_SETTINGS_INPUT");
  if (!path) return;
  static std::ifstream input(std::filesystem::u8path(path));
  static int frame = -1;
  if (frame < 0 && !(input >> frame)) return;
  const int now = ImGui::GetFrameCount();
  auto& io = ImGui::GetIO();
  while (frame >= 0 && frame <= now) {
    std::string operation;
    input >> operation;
    if (operation == "mouse") {
      float x = 0, y = 0;
      int down = 0;
      if (input >> x >> y >> down) {
        io.AddMousePosEvent(x, y);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, down != 0);
      }
    } else if (operation == "wheel") {
      float y = 0;
      if (input >> y) io.AddMouseWheelEvent(0.0f, y);
    } else if (operation == "key") {
      std::string key;
      int down = 0;
      if (input >> key >> down) {
        constexpr std::pair<const char*, ImGuiKey> keys[] = {
          {"Down", ImGuiKey_DownArrow}, {"Enter", ImGuiKey_Enter}, {"Home", ImGuiKey_Home},
          {"Delete", ImGuiKey_Delete}, {"Tab", ImGuiKey_Tab}, {"Escape", ImGuiKey_Escape},
          {"F", ImGuiKey_F}, {"Ctrl", ImGuiMod_Ctrl}, {"Slash", ImGuiKey_Slash}, {"F1", ImGuiKey_F1},
        };
        for (const auto& entry : keys) if (key == entry.first) io.AddKeyEvent(entry.second, down != 0);
      }
    } else if (operation == "text") {
      std::string text;
      std::getline(input >> std::ws, text);
      io.AddInputCharactersUTF8(text.c_str());
    }
    if (!(input >> frame)) frame = -1;
  }
}

void settings_help(const char* text) {
  if (!text || !*text || !settings_fills_window()) return;
  if (pointer_help && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) hovered_help = text;
  if (ImGui::IsItemFocused() || (ImGui::GetFocusID() != 0 && settings_page::observer &&
      settings_page::observer->labels.count(ImGui::GetFocusID()) &&
      ImGui::GetCurrentWindow() == GImGui->NavWindow &&
      GImGui->LastItemData.Rect.Contains(ImGui::WindowRectRelToAbs(GImGui->NavWindow,
          GImGui->NavWindow->NavRectRel[GImGui->NavLayer])))) focused_help = text;
}

void settings_draw_dialog(SettingsPageContext& page) {
  auto& state = page.state;
  // A key, a typed character or a button (controller or mouse) hands the description to focus;
  // moving the pointer hands it back.
  for (const auto& event : GImGui->InputEventsTrail) {
    const bool key = (event.Type == ImGuiInputEventType_Key && event.Key.Down) || event.Type == ImGuiInputEventType_Text;
    if (key || (event.Type == ImGuiInputEventType_MouseButton && event.MouseButton.Down)) pointer_help = false;
    if (key) pointer_since_key = false;
    else if (event.Type == ImGuiInputEventType_MousePos && ImGui::IsMousePosValid()) pointer_help = pointer_since_key = true;
  }
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize(display);
  ImGui::Begin("##settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
  if (state.place_overlay) {
    ImGui::TextWrapped("Drag a controller to move it. Drag an edge to resize it.");
    if (ImGui::Button("Done")) state.place_overlay = false;
    ImGui::End();
    return;
  }
  struct Dialog {
    Json description;
    std::vector<Placement> rows;
    double refresh_at = 0;
    int select_tab = -1;
    bool advanced = false;
    bool refocus = false;
    std::string go_to, go_group, error;
    const ControllerSearchControl* controller_target = nullptr;
    std::map<std::string, CustomValue> custom;
    char search[128]{};
  };
  static Dialog dialog;
  if (ImGui::IsWindowAppearing()) {
    dialog.select_tab = state.active_tab;
    dialog.advanced = state.active_tab == kGeckoTab || settings_view::load_advanced(page.options.settings_path);
    dialog.refresh_at = 0;
  }
  const bool was_advanced = dialog.advanced;
  if (page.refresh) dialog.refresh_at = 0;   // the settings file changed under the window
  editing = {};
  ImGuiID search_id = 0;
  if (ImGui::GetTime() >= dialog.refresh_at) {
    dialog.description = settings_interface::window_description(page.options);
    dialog.rows = settings_view::placements(dialog.description);
    dialog.refresh_at = ImGui::GetTime() + 2.0;
  }
  focused_help.clear();
  hovered_help.clear();

  // The Description box holds its heading and two lines of text, with no scrollbar.
  constexpr float kDescriptionPadding = 4.0f;
  const auto& style = ImGui::GetStyle();
  const float description_height = 2 * kDescriptionPadding + 2 * style.ChildBorderSize + ImGui::GetFontSize() +
      2 * style.SeparatorTextPadding.y + style.ItemSpacing.y + 2 * ImGui::GetTextLineHeight() + 2.0f;
  const float footer = ImGui::GetFrameHeightWithSpacing() + description_height + style.ItemSpacing.y;
  if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
    for (int i = 0; i < int(std::size(kTabs)); ++i) {
      if (!*kTabs[i] || (!dialog.advanced && i == kGeckoTab)) continue;
      const auto flags = dialog.select_tab == i ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
      if (!ImGui::BeginTabItem(kTabs[i], nullptr, flags)) continue;
      if (dialog.select_tab == i) dialog.select_tab = -1;
      state.active_tab = i;
      const float available = ImGui::GetContentRegionAvail().x;
      const float advanced_width = ImGui::CalcTextSize("Advanced").x + ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
      const float reserve = advanced_width + ImGui::CalcTextSize("Clear").x +
          2 * (style.FramePadding.x + style.ItemSpacing.x);
      ImGui::SetNextItemWidth(std::clamp(available - reserve, 1.0f, 270.0f));
      const auto& io = ImGui::GetIO();
      if ((io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) ||
          (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Slash, false))) {
        ImGui::ActivateItemByID(ImGui::GetID("##search"));
      }
      ImGui::InputTextWithHint("##search", "Search settings", dialog.search, sizeof dialog.search,
                               ImGuiInputTextFlags_AutoSelectAll);
      search_id = ImGui::GetItemID();
      settings_help("Find a setting across all tabs by its name.");
      if (dialog.search[0]) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) dialog.search[0] = '\0';
      }
      ImGui::SameLine(ImGui::GetCursorPosX() + available - advanced_width);
      if (settings_widgets::Checkbox("Advanced", &dialog.advanced) && !dialog.advanced && i == kGeckoTab)
        dialog.select_tab = 0;
      settings_help("Show more settings, including Gecko Codes and controller tuning. Search also points to options in the game.");
      page.advanced = dialog.advanced;
      ImGui::BeginChild(dialog.search[0] ? "results" : "page", {0, -footer}, ImGuiChildFlags_NavFlattened);
      if (dialog.search[0]) {
        bool found = false;
        for (const auto& control : settings_controller_search_controls()) {
          if (!settings_search::matches(dialog.search, std::string(control.label) + " Controls Controllers")) continue;
          found = true;
          using Device = ControllerSearchControl::Device;
          const bool reveal = !dialog.advanced && control.device != Device::Current && control.device != Device::Keyboard;
          const std::string result = control.label + " (Controls / Controllers)" + (reveal ? "  [Advanced]" : "");
          if (ImGui::Selectable(result.c_str())) {
            if (reveal) dialog.advanced = true;
            dialog.select_tab = 3;
            dialog.controller_target = &control;
            dialog.refocus = true;
            dialog.search[0] = '\0';
            break;
          }
        }
        for (const auto& place : dialog.rows) {
          if (!dialog.search[0]) break;
          const auto& entry = *place.entry;
          if (place.tab == "Controls" && place.action) continue;  // indexed at the actual widget above
          if (!place.matches(dialog.search)) continue;
          found = true;
          if (place.codes_path) {
            ImGui::TextWrapped("Set in game via Options > Codes > %s", place.codes_path);
            continue;
          }
          const auto& label = entry["label"].get_ref<const std::string&>();
          ImGui::PushID(entry["id"].get_ref<const std::string&>().c_str());
          ImGui::PushID(place.tab.c_str());
          const bool reveal = !place.shown(dialog.advanced);
          const std::string result = label + " (" + place.tab + " / " + place.group + ")" + (reveal ? "  [Advanced]" : "");
          const bool selected = ImGui::Selectable(result.c_str());
          settings_help(edit_help(entry).c_str());
          ImGui::PopID();
          ImGui::PopID();
          if (selected) {
            if (reveal) dialog.advanced = true;
            for (int tab = 0; tab < int(std::size(kTabs)); ++tab)
              if (place.tab == kTabs[tab]) dialog.select_tab = tab;
            dialog.search[0] = '\0';
            dialog.go_to = entry["id"].get<std::string>();
            dialog.go_group = place.group;
            dialog.refocus = true;
            break;
          }
        }
        if (!found) ImGui::TextUnformatted("No matching settings.");
      } else {
        if (i == 3 && dialog.controller_target) {
          settings_focus_controller_control(*dialog.controller_target);
          if (!dialog.refocus) dialog.controller_target = nullptr;
        }
        state.page_navigation.begin(i, dialog.advanced ? 0 : 1);
        settings_page::observer = &state.page_navigation;
        for (const auto& tab : dialog.description["tabs"]) {
          if (tab["id"] != kTabs[i]) continue;
          for (const auto& group : tab["groups"]) {
            const auto& name = group["id"].get_ref<const std::string&>();
            const auto in_group = [&](const Placement& place) {
              return place.shown(dialog.advanced) && place.tab == kTabs[i] && place.group == name;
            };
            if (std::none_of(dialog.rows.begin(), dialog.rows.end(), in_group)) continue;
            ImGui::BeginChild(name.c_str(), {0, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
            ImGui::SeparatorText(name.c_str());
            // The captions of the group's form rows share one column, as wide as the longest.
            float label_column = 0.0f;
            for (const auto& place : dialog.rows) {
              if (!in_group(place) || place.action || (*place.entry)["type"] == "toggle" ||
                  !place.entry->value("visible", true)) continue;
              label_column = std::max(label_column,
                  ImGui::CalcTextSize((*place.entry)["label"].get_ref<const std::string&>().c_str()).x);
            }
            label_column = std::min(label_column, std::floor(ImGui::GetContentRegionAvail().x * 0.45f));
            // Checkboxes with short captions that follow each other pair up in two columns, as
            // Dolphin lays them out.
            const float column_start = ImGui::GetCursorPosX();
            const float half = std::floor(ImGui::GetContentRegionAvail().x * 0.5f);
            bool right_column = false;
            for (const auto& place : dialog.rows) {
              if (!in_group(place)) continue;
              const auto& entry = *place.entry;
              const auto& id = entry["id"].get_ref<const std::string&>();
              const bool focus = dialog.go_to == id && dialog.go_group == name && dialog.select_tab == -1;
              if (!entry.value("visible", true) && !focus) continue;
              const bool paired = !place.action && entry["type"] == "toggle" &&
                  ImGui::CalcTextSize(entry["label"].get_ref<const std::string&>().c_str()).x + 24.0f < half;
              if (paired && right_column) ImGui::SameLine(column_start + half);
              right_column = paired && !right_column;
              ImGui::PushID(id.c_str());
              if (place.action) {
                if (focus) settings_page::focus_next();
                settings_draw_action(id, entry["label"].get_ref<const std::string&>().c_str(), page);
              } else {
                Json value = entry["value"];
                ImGui::BeginDisabled(!entry.value("enabled", true));
                ImGui::BeginGroup();
                const bool edited = edit_control(entry, value, dialog.custom[id], focus, state, label_column);
                const bool activating = focus && !entry.value("enabled", true);
                ImGui::EndGroup();
                // A reload of the settings file leaves this control's keys alone while it is in use.
                if (ImGui::IsItemActive() || ImGui::IsPopupOpen("Custom value")) {
                  if (entry.contains("storage_keys"))
                    for (const auto& key : entry["storage_keys"]) editing.keys.insert(key.get<std::string>());
                  else editing.keys.insert(id);
                }
                ImGui::EndDisabled();
                if (activating) ImGui::ScrollToItem();
                if (edited) {
                  dialog.error.clear();
                  page.changed |= settings_interface::edit_window(page.options, id, value, dialog.error);
                }
              }
              if (focus && !dialog.refocus) dialog.go_to.clear();
              ImGui::PopID();
            }
            ImGui::EndChild();
          }
        }
        // Expanding Advanced changes the group's height. Focus again with its new scroll range.
        if (dialog.select_tab == -1) dialog.refocus = false;
        settings_page::observer = nullptr;
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  if (was_advanced != dialog.advanced)
    dialog.error = settings_view::save_advanced(page.options.settings_path, dialog.advanced) ? "" :
        "Could not save the Advanced preference for next time.";
  if (page.changed || page.refresh) dialog.refresh_at = 0;
  // Anything else in use (a control on the Controls page, say) holds a reload back until released.
  editing.other = editing.keys.empty() && ImGui::IsAnyItemActive() && ImGui::GetActiveID() != search_id;
  // While the pointer is on the Description, to scroll a long text, it keeps the text it shows; a
  // key or controller button hands it back to focus.
  static std::string help, shown;
  static ImGuiID description_window = 0, description_scrollbar = 0;
  const ImGuiWindow* hovered = GImGui->HoveredWindow;
  const bool on_description = hovered && description_window &&
      (hovered->ID == description_window || (hovered->ParentWindow && hovered->ParentWindow->ID == description_window));
  const bool scrolling = description_scrollbar && ImGui::GetActiveID() == description_scrollbar;
  if (!(pointer_since_key && (on_description || scrolling)))
    help = !hovered_help.empty() ? hovered_help : focused_help;
  const auto& failure = settings_store::save_error();
  const auto& description = !failure.empty() ? failure : !dialog.error.empty() ? dialog.error : help;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, kDescriptionPadding));
  ImGui::BeginChild("##description", {0, description_height}, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
  description_window = ImGui::GetCurrentWindow()->ID;
  ImGui::SeparatorText("Description");
  // The text under the heading: two lines with no scrollbar at the default size; a text that does
  // not fit (a narrow window) gets a scrollbar, so none of it is ever cut off. Keyboard and
  // controller focus never stop on it (the Description would then describe itself).
  ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
  ImGui::BeginChild("##description_text", {0, 0});
  description_scrollbar = ImGui::GetWindowScrollbarID(ImGui::GetCurrentWindow(), ImGuiAxis_Y);
  if (description != shown) {
    shown = description;
    ImGui::SetScrollY(0.0f);
  }
  if (!description.empty()) ImGui::TextWrapped("%s", description.c_str());
  else ImGui::TextDisabled("Point to a setting or move focus to read about it.");
  ImGui::EndChild();
  ImGui::PopItemFlag();
  ImGui::EndChild();
  ImGui::PopStyleVar();
  constexpr float close_width = 88.0f;
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - close_width));
  if (ImGui::Button("Close", {close_width, 0})) state.open = false;
  ImGui::End();
}
}  // namespace gx
