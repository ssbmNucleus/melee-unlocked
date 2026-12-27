// SPDX-License-Identifier: GPL-2.0-or-later
#include "settings_interface.h"
#include "settings_store.h"
#include "settings_runtime.h"
#include "audio.h"
#include "cli_flags.h"
#include "host_input.h"
#include "host_options.h"
#include <exception>
#include <string>
#include <vector>
#include "window.h"
#include "gx_backend.h"
#include "gx_d3d12.h"
#include "cosmetic_mods.h"
#include "practice_menu.h"
#include "product_identity.h"
#include "texture_replacements.h"
#include "user_data.h"
#include "user_gecko.h"
#include "../abi/mu_host.h"
#include "../abi/mu_lcancel_flash.h"
#include <nlohmann/json.hpp>
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace gx::settings_interface {
namespace {

using Json = nlohmann::ordered_json;
using settings_store::Lines;
namespace fs = std::filesystem;
constexpr int kVersion = 1;

enum class Codec { Plain, Display, Antialiasing, Vsync, Quality, SdlAudioMode, Percents,
                   Ping, Bit, Pack, Gecko };
enum class Kind { Toggle, Choice, Number, Slider, Color, Text, Path };
constexpr const char* kTypes[] = {"toggle", "choice", "number", "slider", "color", "text", "path"};

struct Setting {
  Setting(const char* id, const char* tab, const char* group, const char* label,
          const char* help, Kind kind, Codec codec)
      : id(id), kind(kind), codec(codec),
        info{{"id", id}, {"label", label}, {"help", help}, {"tab", tab}, {"group", group},
             {"type", kTypes[static_cast<int>(kind)]}, {"applies", "live"},
             {"platforms", {"windows", "linux", "macos"}}} {}
  std::string id;
  Kind kind;
  Codec codec;
  Json info;
  uint32_t bit = 0;
  std::string name;
  std::string disabled_reason;

  Setting& next() { info["applies"] = "next_launch"; return *this; }
  Setting& windows() { info["platforms"] = {"windows"}; return *this; }
  Setting& when(const char* id, Json values) {
    info["shown_when"] = {{"id", id}, {"one_of", std::move(values)}};
    return *this;
  }
  Setting& nonempty(const char* id) {
    info["shown_when"] = {{"id", id}, {"nonempty", true}};
    return *this;
  }
  Setting& enabled(const char* id, Json values, const char* reason) {
    info["enabled_when"] = {{"id", id}, {"one_of", std::move(values)}};
    disabled_reason = reason;
    return *this;
  }
  Setting& keys(std::initializer_list<const char*> keys) { info["storage_keys"] = keys; return *this; }
  Setting& alternate(const char* group) {
    info["also_in"] = {{{"tab", "Gecko Codes"}, {"group", group}, {"order", info["order"]}}};
    return *this;
  }
  Setting& options(std::initializer_list<std::pair<Json, const char*>> choices) {
    info["choices"] = Json::array();
    for (const auto& [value, label] : choices) info["choices"].push_back({{"value", value}, {"label", label}});
    return *this;
  }
};

struct Registry {
  explicit Registry(Platform platform) : platform(platform) {}
  Platform platform;
  std::vector<Setting> rows;
  Json actions = Json::array();
  Json tabs = Json::array();
  const char* tab = "Video";
  const char* group = "Display";
  int next_order = 0;

  void register_group() {
    auto found = std::find_if(tabs.begin(), tabs.end(), [&](const Json& t) { return t["id"] == tab; });
    if (found == tabs.end()) {
      tabs.push_back({{"id", tab}, {"order", tabs.size()}, {"groups", Json::array()}});
      found = std::prev(tabs.end());
    }
    auto& groups = (*found)["groups"];
    if (std::none_of(groups.begin(), groups.end(), [&](const Json& g) { return g["id"] == group; }))
      groups.push_back({{"id", group}, {"order", groups.size()}});
  }

  void place(Json& item) {
    register_group();
    item["order"] = next_order++;
  }

  Setting& add(const char* id, const char* label, const char* help, Kind kind, Codec codec = Codec::Plain) {
    auto& row = rows.emplace_back(id, tab, group, label, help, kind, codec);
    place(row.info);
    return row;
  }
  Setting& toggle(const char* id, const char* label, const char* help, Codec codec = Codec::Plain) {
    return add(id, label, help, Kind::Toggle, codec);
  }
  Setting& choice(const char* id, const char* label, const char* help,
                  std::initializer_list<const char*> labels, Codec codec = Codec::Plain, int first = 0) {
    auto& row = add(id, label, help, Kind::Choice, codec);
    row.info["choices"] = Json::array();
    for (const char* text : labels) row.info["choices"].push_back({{"value", first++}, {"label", text}});
    return row;
  }
  Setting& number(const char* id, const char* label, const char* help, int min, int max,
                  const char* unit = "", Kind kind = Kind::Slider, Codec codec = Codec::Plain) {
    auto& row = add(id, label, help, kind, codec);
    row.info["min"] = min;
    row.info["max"] = max;
    row.info["step"] = 1;
    if (*unit) row.info["unit"] = unit;
    return row;
  }
  void bit(const char* id, const char* key, uint32_t bit, const char* label, const char* help) {
    auto& row = toggle(id, label, help, Codec::Bit).keys({key});
    row.bit = bit;
  }
  Json& action(const char* id, const char* label) {
    actions.push_back({{"id", id}, {"label", label}, {"tab", tab}, {"group", group}, {"supported", false}});
    place(actions.back());
    return actions.back();
  }
};

#include "settings_interface_registry.inc"

// The reader and writer already own each INI encoding. Project the writer's
// normalized snapshot onto the JSON controls and feed edits back to the reader.
using Values = std::map<std::string, std::string>;

Values normalized_values(const std::string& text) {
  Values values;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    const auto space = line.find(' ');
    if (space != std::string::npos) values[line.substr(0, space)] = line.substr(space + 1);
  }
  return values;
}

struct Snapshot {
  RenderOptions options;
  Values values;
  bool gecko_chosen;
  std::vector<std::string> disabled_packs;
  std::vector<user_gecko::Code> codes;

  Snapshot(const RenderOptions& live, const std::string& snapshot)
      : options(live), values(normalized_values(snapshot)),
        gecko_chosen(settings_store::panel_values().gecko_chosen),
        disabled_packs(texture_replacements::disabled_sources()), codes(user_gecko::codes()) {}

  Snapshot(const std::string& path, const std::string& disk, Platform platform) {
    options.settings_path = path;
    options.native_source = true;
    values = normalized_values(settings_store::decode_for_interface(options, disk));
    gecko_chosen = settings_store::panel_values().gecko_chosen;
    disabled_packs = texture_replacements::disabled_sources();
    codes = user_gecko::codes();
  }

  std::string get(const std::string& key) const {
    const auto it = values.find(key);
    return it == values.end() ? std::string{} : it->second;
  }
  bool on(const std::string& key) const { return get(key) == "1"; }
  int integer(const std::string& key) const { return std::atoi(get(key).c_str()); }
  uint32_t word(const std::string& key) const { return std::strtoul(get(key).c_str(), nullptr, 16); }
};

struct Quality {
  int scale, ssaa, anisotropy;
  double fps;
  SubFrameMode subframe;
};
constexpr Quality kQuality[] = {
    {1, 1, 1, 60, SubFrameMode::Off},
    {2, 1, 4, -1, SubFrameMode::Authored},
    {0, 1, 4, -1, SubFrameMode::Authored},
    {0, 2, 16, -1, SubFrameMode::Authored}};
constexpr int kCustomQuality = static_cast<int>(std::size(kQuality));

int quality_of(const RenderOptions& o) {
  for (int i = 0; i < kCustomQuality; ++i) {
    const auto& p = kQuality[i];
    if (o.efb_scale == p.scale && o.anisotropy == p.anisotropy && o.fps_cap == p.fps &&
        o.subframe == p.subframe && o.ssaa == p.ssaa) return i;
  }
  return kCustomQuality;
}

bool quality_applied(const Quality& q, const RenderOptions& o) {
  return o.efb_scale == q.scale && o.ssaa == q.ssaa && o.anisotropy == q.anisotropy &&
         o.fps_cap == q.fps && o.subframe == q.subframe;
}

bool gecko_editable(const user_gecko::Code& code) {
  const char* built_in = user_gecko::native_equivalent(code);
  return (code.supported && !built_in) || built_in == user_gecko::kArcadeHitboxCodeLabel;
}

std::string hex(uint32_t word) {
  std::ostringstream out;
  out << std::uppercase << std::hex << word;
  return out.str();
}

std::string rgb(uint32_t color) {
  const auto digits = hex(color & 0xFFFFFFu);
  return "#" + std::string(6 - digits.size(), '0') + digits;
}

Json value_of(const Setting& row, const Snapshot& s) {
  const auto& o = s.options;
  switch (row.codec) {
    case Codec::Plain: break;
    case Codec::Display: return o.exclusive_fullscreen ? 2 : o.fullscreen ? 1 : 0;
    case Codec::Antialiasing: return o.ssaa > 1 ? o.ssaa + 2 : o.msaa == 8 ? 3 : o.msaa == 4 ? 2 : o.msaa == 2 ? 1 : 0;
    case Codec::Vsync: return o.vsync;
    case Codec::SdlAudioMode: return o.audio_mode == 3 ? 0 : o.audio_mode;
    case Codec::Quality: return quality_of(o);
    case Codec::Percents: return o.hide_percents ? 2 : o.hide_hud_emblems ? 1 : 0;
    case Codec::Ping: return !o.show_ping ? 0 : o.live_ping ? 2 : 1;
    case Codec::Bit: {
      const auto key = row.info["storage_keys"][0].get<std::string>();
      const uint32_t bits = key == "inputoverlayports" ? s.integer(key) : s.word(key);
      return (bits & row.bit) != 0;
    }
    case Codec::Pack:
      return std::find(s.disabled_packs.begin(), s.disabled_packs.end(), row.name) == s.disabled_packs.end();
    case Codec::Gecko:
      for (const auto& code : s.codes) {
        if (code.name != row.name) continue;
        return gecko_editable(code) ? code.enabled : code.wanted;
      }
      return false;
  }
  // Nothing saved: the month folders a start uses (--replay-month-folders, or a plain start
  // following the Slippi Launcher's monthly folders), so the box shows what happens. The window shows
  // the default of the game it follows (F1 in another game brings an open window to that one), else
  // its own launch's.
  if (row.id == "replay_month_folders" && s.get(row.id).empty())
    return settings_runtime::followed_replay_month_folders().value_or(host::options.replay_month_folders_launch);
  if (row.kind == Kind::Toggle) return s.on(row.id);
  if (row.id == "stick_modifier_percent" && s.get(row.id).empty()) return 50;
  if (row.kind == Kind::Color) {
    const auto value = s.get(row.id);
    if (value == "-") return nullptr;
    if (!value.empty() && value == row.info.value("port_color", "")) return value;
    return rgb(s.word(row.id));
  }
  if (row.kind == Kind::Text || row.kind == Kind::Path || row.info.contains("device_choices") ||
      row.id == "window" || row.id == "backend") return s.get(row.id);
  if (row.id == "fps") return o.fps_cap;
  return s.integer(row.id);
}

void set_line(Lines& lines, const std::string& key, const std::string& value) {
  lines[key] = {key + " " + value};
}

std::string decimal(double number) {
  std::ostringstream out;
  out << std::setprecision(std::numeric_limits<double>::max_digits10) << number;
  return out.str();
}

uint32_t saved_word(const Lines& saved, const std::string& key) {
  // A word in the raw file may carry compatibility bits the loader masks off.
  const auto it = saved.find(key);
  if (it == saved.end()) return 0;
  for (auto line = it->second.rbegin(); line != it->second.rend(); ++line) {
    std::istringstream entry(*line);
    std::string name, value;
    if (entry >> name >> value) return std::strtoul(value.c_str(), nullptr, 16);
  }
  return 0;
}

bool line_value(const std::string& text) {
  return text.find_first_of(std::string("\r\n\0", 3)) == std::string::npos &&
         (text.empty() || (text.front() != ' ' && text.front() != '\t' &&
                           text.back() != ' ' && text.back() != '\t'));
}

Lines encode(const Setting& row, const Json& value, const Snapshot& s, const Lines& saved) {
  Lines lines;
  const auto put = [&](const std::string& key, int n) { set_line(lines, key, std::to_string(n)); };
  const int n = value.is_number() && row.id != "fps" ? value.get<int>() : 0;
  switch (row.codec) {
    case Codec::SdlAudioMode:
    case Codec::Plain: {
      if (row.kind == Kind::Toggle) put(row.id, value.get<bool>());
      else if (row.kind == Kind::Color) {
        const auto color = value.is_null() ? std::string("-") : value.get<std::string>();
        set_line(lines, row.id, color[0] == '#' ? color.substr(1) : color);
      }
      else if (value.is_string()) set_line(lines, row.id, value.get<std::string>());
      else if (row.id == "fps") set_line(lines, row.id, decimal(value.get<double>()));
      else put(row.id, n);
      if (row.id == "backend") put("vulkandefault", 1);   // a choice, not the old default line (settings_file.cpp)
      if (row.id == "audio_mode" && n == 1) put("audio_buffer_ms", 30);
      if (row.id == "palstockicons" && value == true) put("stockhudscale", 85);
      if (row.id == "stockhudscale") put("palstockicons", false);
      if (row.id == "lcancel_flash_mode") put("lcancelindicator", mu_lcancel_renderer_mode(n));
      break;
    }
    case Codec::Display: put("fullscreen", n == 1); put("exclusivefullscreen", n == 2); break;
    case Codec::Antialiasing:
      put("msaa", n >= 1 && n <= 3 ? 1 << n : 1);
      put("ssaa", n >= 4 ? n - 2 : 1);
      break;
    case Codec::Vsync: put("vsync", value.get<bool>()); put("vsyncchoice", true); break;
    case Codec::Quality: {
      const Quality& q = kQuality[n];
      put("scale", q.scale);
      put("ssaa", q.ssaa);
      put("anisotropy", q.anisotropy);
      set_line(lines, "fps", decimal(q.fps));
      put("subframe", q.subframe == SubFrameMode::Off ? 0 : q.subframe == SubFrameMode::AuthoredInterpolate ? 2 : 1);
      break;
    }
    case Codec::Percents: put("hide_hud_emblems", n == 1); put("hide_percents", n == 2); break;
    case Codec::Ping: put("showping", n != 0); if (n != 0) put("liveping", n == 2); break;
    case Codec::Bit: {
      const auto key = row.info["storage_keys"][0].get<std::string>();
      const uint32_t bits = key == "inputoverlayports" ? s.integer(key) : saved_word(saved, key);
      const auto updated = value.get<bool>() ? bits | row.bit : bits & ~row.bit;
      set_line(lines, key, key == "inputoverlayports" ? std::to_string(updated) : hex(updated));
      break;
    }
    case Codec::Pack: {
      const auto key = "texpackoff " + row.name;
      lines[key] = value == true ? std::vector<std::string>{} : std::vector<std::string>{key};
      break;
    }
    case Codec::Gecko: {
      put("geckochosen", true);
      // Seed the explicit list from the loaded file on the first edit. This includes
      // codes the current engine cannot run. Old lines were ignored until now.
      if (!s.gecko_chosen) {
        for (const auto& [key, entries] : saved)
          if (key.compare(0, 10, "geckocode ") == 0) lines[key] = {};
        for (const auto& code : s.codes) {
          if ((code.enabled || code.wanted) && line_value(code.name) && !code.name.empty()) {
            const auto key = "geckocode " + code.name;
            lines[key] = {key};
          }
        }
      }
      const auto key = "geckocode " + row.name;
      lines[key] = value == true ? std::vector<std::string>{key} : std::vector<std::string>{};
      break;
    }
  }
  return lines;
}

bool valid_window_size(const Json& limits, const std::string& text) {
  if (text == "follow") return true;
  const auto separator = text.find('x');
  if (separator == std::string::npos) return false;
  const char* begin = text.data();
  const char* split = begin + separator;
  const char* end = begin + text.size();
  int w = 0, h = 0;
  const auto width = std::from_chars(begin, split, w);
  const auto height = std::from_chars(split + 1, end, h);
  return width.ec == std::errc{} && width.ptr == split && height.ec == std::errc{} && height.ptr == end &&
         w >= limits["min_width"].get<int>() && h >= limits["min_height"].get<int>() &&
         text == std::to_string(w) + "x" + std::to_string(h);
}

bool valid(const Setting& row, const Json& value) {
  if (row.kind == Kind::Toggle) return value.is_boolean();
  if (row.kind == Kind::Choice) {
    if (!value.is_string() && !value.is_number()) return false;
    for (const auto& choice : row.info["choices"])
      if (value == choice["value"] && !choice.value("read_only", false)) return true;
    if (row.info.contains("custom_size") && value.is_string())
      return valid_window_size(row.info["custom_size"], value.get<std::string>());
    if (row.info.contains("device_choices") && value.is_string())
      return line_value(value.get_ref<const std::string&>());
    if (row.info.contains("custom_range") && value.is_number()) {
      const auto& range = row.info["custom_range"];
      const double n = value.get<double>();
      return n >= range["min"].get<double>() && n <= range["max"].get<double>() &&
             (!range.contains("step") || std::floor(n) == n);
    }
    return false;
  }
  if (row.kind == Kind::Number || row.kind == Kind::Slider) {
    if (!value.is_number()) return false;
    const double n = value.get<double>();
    return n >= row.info["min"].get<double>() && n <= row.info["max"].get<double>() && std::floor(n) == n;
  }
  if (row.kind == Kind::Color) {
    if (value.is_null()) return row.info.value("nullable", false);
    if (!value.is_string()) return false;
    const auto& v = value.get_ref<const std::string&>();
    if (!v.empty() && v == row.info.value("port_color", "")) return true;
    return v.size() == 7 && v[0] == '#' && v.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos;
  }
  if (!value.is_string()) return false;
  const auto& v = value.get_ref<const std::string&>();
  // A picked folder can end in spaces, which the loader keeps; like any value it is one line.
  if (row.info.contains("picker"))
    return v.find_first_of(std::string("\r\n\0", 3)) == std::string::npos &&
           (v.empty() || (v.front() != ' ' && v.front() != '\t'));
  return line_value(v) && (row.kind != Kind::Text || v.size() <= row.info["max_bytes"].get<size_t>());
}

Json canonical_edit(const Setting& row, Json value) {
  if ((row.kind == Kind::Color || row.kind == Kind::Text) && value.is_string()) {
    auto& text = value.get_ref<std::string&>();
    for (char& c : text) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
  }
  return value;
}

void add_dynamic_rows(Registry& registry, const Snapshot& snapshot, const std::vector<std::string>& packs) {
#if MU_TEXTURE_PACKS
  registry.tab = "Video";
  registry.group = "HUD and texture packs";
  for (const auto& name : packs) {
    if (!line_value(name)) continue;
    auto& row = registry.toggle(("texpackoff:" + name).c_str(), name.c_str(), "Turn this texture pack on or off.", Codec::Pack);
    row.name = name;
    row.keys({"texpackoff"});
  }
  registry.action("texture_prefetch_progress", "Loading textures");
#else
  (void)packs;
#endif
  registry.tab = "Gecko Codes";
  registry.group = "Your codes";
  for (const auto& code : snapshot.codes) {
    if (code.name.empty() || !line_value(code.name)) continue;
    const bool supported = gecko_editable(code);
    const auto id = "geckocode:" + code.name;
    if (std::any_of(registry.rows.begin(), registry.rows.end(), [&](const Setting& row) { return row.id == id; })) continue;
    std::string help = code.fn_bytes.empty() ? "Writes game variables only, so it runs on the Source Port too."
                                            : "Only makes a game function give a fixed answer, which the Source Port does too.";
    help += " Never applied online or in replays.";
    const char* built_in = user_gecko::native_equivalent(code);
    if (built_in == user_gecko::kArcadeHitboxCodeLabel)
      help = "Shows attack hitboxes as in Arcade look, in offline matches and replays only.";
    auto& row = registry.toggle(id.c_str(), code.name.c_str(), supported ? help.c_str() : code.reason.c_str(), Codec::Gecko);
    row.name = code.name;
    row.keys({"geckocode", "geckochosen"});
    row.info["editable"] = supported;
    if (!supported) row.disabled_reason = built_in ? std::string("Use the built-in control: ") + built_in + "."
                                                   : "This code cannot run in this build.";
  }
  registry.action("add_gecko_code", "+ Add Gecko code");
}

bool on_platform(const Json& info, Platform platform) {
  if (!info.contains("platforms")) return true;
  const auto& platforms = info["platforms"];
  const char* name = platform == Platform::Windows ? "windows" : platform == Platform::Linux ? "linux" : "macos";
  return std::find(platforms.begin(), platforms.end(), Json(name)) != platforms.end();
}

fs::path program_folder() {
  wchar_t exe[32768];
  const auto size = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
  return size && size < std::size(exe) ? fs::path(std::wstring(exe, size)).parent_path() : fs::current_path();
}

Json path_choices(const Json& info, const std::string& selected, const fs::path& profile) {
  Json choices = {{{"value", ""}, {"label", info["empty_label"]}}};
  const auto folder = info["folder"].get<std::string>();
  std::vector<std::string> paths;
#ifdef __APPLE__
  const auto root = profile / folder;
#else
  const auto root = program_folder() / folder;
#endif
  std::error_code ec;
  for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end && paths.size() < 4000; it.increment(ec)) {
    std::error_code kind;
    if (!it->is_regular_file(kind)) continue;
    auto extension = it->path().extension().u8string();
    for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const auto& extensions = info["extensions"];
    if (std::find(extensions.begin(), extensions.end(), Json(extension)) != extensions.end())
      paths.push_back(it->path().filename().u8string());
  }
  if (!selected.empty() && std::find(paths.begin(), paths.end(), selected) == paths.end()) paths.push_back(selected);
  std::sort(paths.begin(), paths.end());
  for (const auto& path : paths) choices.push_back({{"value", path}, {"label", path}});
  return choices;
}

struct Availability {
  bool packs;
  const settings_runtime::Graphics* graphics = nullptr;
};

void disable(Json& info, const char* field, const std::string& reason) {
  info[field] = false;
  info["reason"] = reason;
}

bool condition_matches(const Registry& registry, const Json& condition, const Snapshot& current) {
  const auto& id = condition["id"];
  const auto row = std::find_if(registry.rows.begin(), registry.rows.end(), [&](const Setting& r) { return id == r.id; });
  if (row == registry.rows.end()) return false;
  const auto value = value_of(*row, current);
  if (condition.value("nonempty", false)) return value.is_string() && !value.get_ref<const std::string&>().empty();
  const auto& choices = condition["one_of"];
  return std::find(choices.begin(), choices.end(), value) != choices.end();
}

void describe_availability(Json& info, const Setting& row, const Snapshot& current,
                           const Registry& registry, const Availability& available) {
  const auto& o = current.options;
  const auto disable_row = [&](const std::string& reason) { disable(info, "enabled", reason); };
  if (!info.value("editable", true)) disable_row(row.disabled_reason);
  if (host::gameplay::vanilla_only() && (row.codec == Codec::Gecko ||
      row.id == "stadium_frozen" || row.id == "autolcancel" || row.id == "cpu_20xx" ||
      row.id.compare(0, 4, "cpu_") == 0))
    disable_row("Unavailable in a vanilla-only session.");
  if (info.contains("enabled_when") && !condition_matches(registry, info["enabled_when"], current))
    disable_row(row.disabled_reason);
  // Vulkan is selected but could not start, so OpenGL draws the game.
  if (row.id == "crt_filter" && !row.disabled_reason.empty() && available.graphics && available.graphics->renderer != RenderApi::Vulkan)
    disable_row(row.disabled_reason);
  if (row.id == "customtextures" || row.id == "prefetchtextures") {
    if (!available.packs) disable_row("None installed. Press + Add and drop a pack folder in.");
  } else if (row.id == "backend") {
    if (!o.vulkan_cached_available.value_or(true))
      for (auto& choice : info["choices"])
        if (choice["value"] == "vulkan") disable(choice, "available", "Vulkan needs a compatible Vulkan 1.3 graphics driver.");
    if (const auto* live = available.graphics) {
#ifdef _WIN32
      const char* fallback_renderer = "Direct3D 12";
#else
      const char* fallback_renderer = "OpenGL";
#endif
      const char* renderer = live->renderer == RenderApi::Vulkan ? "Vulkan" :
          live->renderer == RenderApi::D3D11 ? "Direct3D 11" : fallback_renderer;
      auto help = info.value("help", std::string{});
      help += std::string(" Last renderer reported by the game: ") + renderer + ".";
      if (live->vulkan_failed_starts > 0)
        help += " Vulkan failed to start. Select Vulkan again to retry it.";
      else if (o.api == RenderApi::Vulkan && live->renderer != RenderApi::Vulkan)
        help += std::string(" Vulkan could not start on this system, so the game is using ") + renderer + ".";
      info["help"] = std::move(help);
    }
  }
  if (info.contains("shown_when") && !condition_matches(registry, info["shown_when"], current)) {
    info["visible"] = false;
    if (!info.contains("reason"))
      disable_row("This control is hidden with the current settings.");
  }
}

Json describe(const Registry& registry, const Snapshot& current, const Snapshot* defaults,
              const Availability& available, const fs::path& profile) {
  Json rows = Json::array();
  for (const auto& row : registry.rows) {
    if (!on_platform(row.info, registry.platform)) continue;
    auto info = row.info;
    if (defaults) info["default"] = value_of(row, *defaults);
    info["value"] = value_of(row, current);
    if (row.kind == Kind::Path && info.contains("picker")) {
      // Any folder from the desktop's folder dialog: the choices are the default and the saved folder.
      info["choices"] = Json::array({Json{{"value", ""}, {"label", info["empty_label"]}}});
      if (const auto saved = current.get(row.id); !saved.empty())
        info["choices"].push_back({{"value", saved}, {"label", saved}});
    } else if (row.kind == Kind::Path) {
      info["choices"] = path_choices(info, current.get(row.id), profile);
    }
    // The saved replay folder was refused, or its drive is not there right now.
    if (row.id == "replay_folder" && current.options.replay_folder_warning)
      info["warning"] = current.options.replay_folder_warning;
    describe_availability(info, row, current, registry, available);
    if (info.contains("device_choices")) {
      auto& choices = info["choices"];
      if (row.id == "audio_device") {
        for (const auto& device : host::audio_list_devices())
          if (!device.id.empty()) choices.push_back({{"value", device.id}, {"label", device.name}});
      } else {
        for (const auto& driver : host::audio_list_asio_drivers())
          choices.push_back({{"value", driver}, {"label", driver}});
      }
      if (std::none_of(choices.begin(), choices.end(), [&](const Json& choice) { return choice["value"] == info["value"]; }))
        choices.push_back({{"value", info["value"]}, {"label", info["value"]}, {"available", false}, {"reason", "This device is not installed."}});
    }
    if (row.id == "window" || row.id == "fps" || row.id == "audio_asio_buffer") {
      auto& choices = info["choices"];
      const auto& value = info["value"];
      if (std::none_of(choices.begin(), choices.end(), [&](const Json& choice) { return choice["value"] == value; }))
        choices.push_back({{"value", value}, {"label", value.is_string() ? value.get<std::string>() : value.dump()}});
    }
    rows.push_back(std::move(info));
  }
  Json actions = Json::array();
  for (const auto& action : registry.actions) if (on_platform(action, registry.platform)) actions.push_back(action);
  return {{"version", kVersion}, {"settings", std::move(rows)}, {"actions", std::move(actions)}, {"tabs", registry.tabs}};
}

Json current_values(const Registry& registry, const Snapshot& current) {
  Json values = Json::object();
  for (const auto& row : registry.rows)
    if (on_platform(row.info, registry.platform)) values[row.id] = value_of(row, current);
  return {{"version", kVersion}, {"values", std::move(values)}};
}

bool apply(const Json& edits, const Registry& registry, const std::string& path,
           const std::string& disk, Lines& changes, Snapshot& current, const Availability& available, std::string& error) {
  for (size_t i = 0; i < edits.size(); ++i) {
    const auto& edit = edits[i];
    if (!edit.is_object() || !edit.contains("id") || !edit["id"].is_string() || !edit.contains("value")) {
      error = "Edit " + std::to_string(i + 1) + " needs a string id and a value.";
      return false;
    }
    const auto id = edit["id"].get<std::string>();
    const auto fail = [&](const std::string& reason) { error = "Setting '" + id + "': " + reason; return false; };
    const auto row = std::find_if(registry.rows.begin(), registry.rows.end(), [&](const Setting& row) { return row.id == id; });
    if (row == registry.rows.end() || !on_platform(row->info, registry.platform)) return fail("unknown setting.");
    if (value_of(*row, current) == edit["value"]) continue;
    if (!valid(*row, edit["value"])) return fail("value does not match the setting's type, choices, or range.");
    const auto wanted = canonical_edit(*row, edit["value"]);
    if (value_of(*row, current) == wanted) continue;
    auto info = row->info;
    describe_availability(info, *row, current, registry, available);
    if (!info.value("enabled", true)) return fail(info["reason"].get<std::string>());
    if (info.contains("choices")) {
      for (const auto& choice : info["choices"])
        if (choice["value"] == wanted && !choice.value("available", true)) return fail(choice["reason"].get<std::string>());
    }
    if (row->id == "replay_folder")
      if (const char* problem = replay_folder_problem(wanted.get<std::string>())) return fail(problem);
    const auto staged = settings_store::replace_lines(disk, changes);
    const auto recipe = row->codec == Codec::Quality ? kQuality[wanted.get<int>()] : Quality{};
    for (auto& [key, lines] : encode(*row, wanted, current, settings_store::lines_by_key(staged))) changes[key] = std::move(lines);
    current = Snapshot(path, settings_store::replace_lines(disk, changes), registry.platform);
    const bool applied = row->codec == Codec::Quality ? quality_applied(recipe, current.options) : value_of(*row, current) == wanted;
    if (!applied) return fail("the game loader would change or ignore this value.");
  }
  return true;
}

}  // namespace

Json window_description(const RenderOptions& options) {
  auto registry = make_registry(kPlatform);
  const Snapshot current(options, settings_store::snapshot_for_window(options));
  const auto packs = texture_replacements::installed_names();
  add_dynamic_rows(registry, current, packs);
  Availability available{!packs.empty()};
  const auto& graphics = settings_runtime::graphics();
  available.graphics = graphics ? &*graphics : nullptr;
  return describe(registry, current, nullptr, available, fs::absolute(fs::u8path(options.settings_path)).parent_path());
}

bool edit_window(RenderOptions& options, const std::string& id, const Json& value, std::string& error) {
  auto registry = make_registry(kPlatform);
  const auto snapshot = settings_store::snapshot_for_window(options);
  const Snapshot current(options, snapshot);
  add_dynamic_rows(registry, current, texture_replacements::installed_names());
  const auto row = std::find_if(registry.rows.begin(), registry.rows.end(), [&](const Setting& r) { return r.id == id; });
  if (row == registry.rows.end() || !valid(*row, value)) {
    error = "Enter a value within the allowed range.";
    return false;
  }
  const auto wanted = canonical_edit(*row, value);
  if (id == "replay_folder") {
    if (const char* problem = replay_folder_problem(wanted.get<std::string>())) {
      error = problem;
      return false;
    }
  }
  if (id == "backend" && wanted == "vulkan") settings_runtime::retry_vulkan(options);
  if (value_of(*row, current) == wanted) return false;
  const auto changes = encode(*row, wanted, current, settings_store::lines_by_key(snapshot));
  settings_store::load_window_edit(options, settings_store::replace_lines(snapshot, changes));
  if (id == "rumble2" && wanted == false) host::input_stop_all_rumble();
  return true;
}

bool requested(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--settings-interface") return true;
    if (host::cli::takes_value(argv[i])) ++i;
  }
  return false;
}

int run(int argc, char** argv, std::string& output, std::string& error, Platform platform) {
  std::string path, operation;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    const auto* spec = host::cli::find(arg);
    if (spec && host::cli::has_trait(*spec, host::cli::kSettingsInterface)) {
      if (!host::cli::takes_value(spec->argument)) {
        if (arg == "--replay-month-folders") host::options.replay_month_folders_launch = true;
        continue;
      }
      auto& target = arg == "--settings-interface" ? operation : path;
      if (target.empty() && i + 1 < argc) { target = argv[++i]; continue; }
    }
    error = "Unexpected or incomplete argument: " + std::string(arg);
    return 2;
  }
  if ((operation != "describe" && operation != "apply") || path.empty()) {
    error = "Use --settings-interface describe|apply --settings-path <file>.";
    return 2;
  }
  try {
    auto registry = make_registry(platform);
    const auto packs = texture_replacements::installed_names();
    Availability available{!packs.empty()};
    Json response;
    if (operation == "describe") {
      std::string disk;
      if (!settings_store::read_file(path, disk)) {
        error = "Could not read settings file '" + path + "'.";
        return 1;
      }
      const Snapshot defaults(path, {}, registry.platform);
      const Snapshot current(path, disk, registry.platform);
      add_dynamic_rows(registry, current, packs);
      response = describe(registry, current, &defaults, available, fs::absolute(fs::u8path(path)).parent_path());
    } else {
      const auto edits = Json::parse(std::cin, nullptr, false);
      if (!edits.is_array()) {
        error = "Apply needs a JSON array of edits on stdin.";
        return 2;
      }
      const bool saved = settings_store::edit_file(path, [&](const std::string& disk, Lines& changes) {
        Snapshot current(path, disk, registry.platform);
        add_dynamic_rows(registry, current, packs);
        if (!apply(edits, registry, path, disk, changes, current, available, error)) return false;
        response = current_values(registry, current);
        return true;
      });
      if (!saved) {
        if (!error.empty()) return 2;
        error = "Could not save settings file '" + path + "' (system error " + std::to_string(GetLastError()) + ").";
        return 1;
      }
    }
    output = response.dump(2, ' ', false, Json::error_handler_t::replace) + "\n";
    return 0;
  } catch (const host::user_data::AgentPathError& e) {
    error = e.what();
    return 2;
  } catch (const std::exception& e) {
    error = "Settings interface: " + std::string(e.what());
    return 1;
  }
}
}  // namespace gx::settings_interface
