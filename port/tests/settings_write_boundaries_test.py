"""Validate settings writer retries, key boundaries, per-bit merges, and stale window edits."""
from online_menu_test import OnlineMenuTest, ROOT, fixture
from source_test_helpers import body


def main():
    source = (ROOT / "port/runtime/gx/settings_file.cpp").read_text(encoding="utf-8")
    names = ("replace_settings_file", "settings_key", "settings_lines", "settings_word",
             "automatic_merge_base", "merge_settings_lines", "merge_settings_file",
             "write_settings_file_impl", "reload_window")
    functions = []
    signatures = {
        "settings_key": "std::string settings_key(const std::string& line)",
        "settings_lines": "SettingsLines settings_lines(const std::string& text, bool binary = false)",
        "automatic_merge_base": "std::string automatic_merge_base(const std::string& disk, const std::string& snapshot)",
        "merge_settings_lines": "std::string merge_settings_lines(const std::string& base, SettingsLines changes, "
                                "const SettingsLines& before = {}, const SettingsLines& after = {})",
        "merge_settings_file": "bool merge_settings_file(const std::string& path_text, SettingsLines changes, "
                               "bool wait, const SettingsLines& before = {}, const SettingsLines& after = {}, "
                               "const std::string* full_snapshot = nullptr)",
    }
    for name in names:
        if name in signatures:
            functions.append(signatures[name] + " {" + body(source, name) + "}")
        else:
            functions.append(fixture.extract(source, name))
    retired = source.split("static constexpr const char* kRetiredKeys[] = ", 1)[1].split(";", 1)[0]
    retired_declaration = "static constexpr const char* kRetiredKeys[] = " + retired + ";\n"
    OnlineMenuTest().compile_fixture("settings-write-boundaries", STUBS + retired_declaration + "\n".join(functions) + CHECKS)


STUBS = r'''
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using SettingsLines = std::map<std::string, std::vector<std::string>>;
namespace fs = std::filesystem;
struct RenderOptions { std::string settings_path, snapshot; };
using DWORD = uint32_t;
enum {
  ERROR_ACCESS_DENIED = 5, ERROR_SHARING_VIOLATION = 32, ERROR_LOCK_VIOLATION = 33,
  MOVEFILE_REPLACE_EXISTING = 1, MOVEFILE_WRITE_THROUGH = 8
};
unsigned long error_code;
int move_attempts, succeeds_at;
bool MoveFileExW(const fs::path::value_type*, const fs::path::value_type*, DWORD flags) {
  assert(flags == (MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
  return ++move_attempts == succeeds_at;
}
unsigned long GetLastError() { return error_code; }
void SetLastError(DWORD code) { error_code = code; }
struct SettingsWriteLock {
  SettingsWriteLock(const fs::path&, bool) {}
  explicit operator bool() const { return true; }
};
std::mutex settings_save_mutex;
SettingsLines settings_baseline, live_audio_disk_baseline;
std::string settings_baseline_path, settings_disk_path, settings_disk_baseline, simulated_disk;
int writes;
std::string serialize_settings(const RenderOptions& options) { return options.snapshot; }
bool read_disk_settings(const fs::path&, std::string& disk) { disk = simulated_disk; return true; }
bool atomic_write_settings(const fs::path&, const std::string& contents, bool) {
  simulated_disk = contents;
  ++writes;
  return true;
}
void load_window_edit(RenderOptions& options, const std::string& text, bool) { options.snapshot = text; }
namespace host::release_scope {
constexpr struct { const char* setting; } kTable[] = {{nullptr}, {"mod_menus_enabled"}, {"mod_stages_enabled"}};
}
SettingsLines settings_values(const RenderOptions&);
#ifdef _WIN32
constexpr bool windows = true;
#else
constexpr bool windows = false;
#define _WIN32 1
#endif
'''

CHECKS = r'''
SettingsLines settings_values(const RenderOptions& options) { return settings_lines(options.snapshot); }

int main() {
  error_code = ERROR_SHARING_VIOLATION;
  move_attempts = 0;
  succeeds_at = 13;
  assert(replace_settings_file("settings.tmp", "settings.ini", true) && move_attempts == 13);
  move_attempts = 0;
  succeeds_at = 14;
  assert(!replace_settings_file("settings.tmp", "settings.ini", true) && move_attempts == 13);
  move_attempts = 0;
  assert(!replace_settings_file("settings.tmp", "settings.ini", false) && move_attempts == 1);

  assert(settings_key("mod_enabled training 1") == "mod_enabled training");
  assert(settings_key("texpackoff Dolphin HD  \t") == "texpackoff Dolphin HD");
  assert(settings_key("geckocode No Rumble") == "geckocode No Rumble");
  assert(settings_key("mod_stages_enabled=1") == "mod_stages_enabled");
  auto lines = settings_lines("volume 71\r\naudio_mode 2\ncustom words", true);
  assert(lines.at("volume")[0] == "volume 71" && lines.at("audio_mode")[0] == "audio_mode 2");
  assert(lines.at("custom")[0] == "custom words");
  assert(settings_lines("volume 71\r", true).at("volume")[0] == "volume 71\r");
  (void) windows;

  settings_disk_baseline = "volume 50\nremoved 1\nsame enabled\n";
  const std::string snapshot = "volume 50\nremoved 1\nsame normalized\nnew_default 2\n";
  const std::string disk = "volume 71\nsame enabled\nnew_other_fixture 17\n";
  const auto merged = settings_lines(automatic_merge_base(disk, snapshot));
  assert(merged.at("volume")[0] == "volume 71" && merged.at("same")[0] == "same normalized");
  assert(!merged.count("removed") && merged.count("new_default") && merged.count("new_other_fixture"));

  // Another writer owns the unrelated bits and nibbles it changed on disk.
  const auto before = settings_lines("community_codes 1\ncpu_ai 10\n");
  const auto after = settings_lines("community_codes 3\ncpu_ai 20\n");
  const auto settings = settings_lines(merge_settings_lines(
    "community_codes 5\ncpu_ai 43\nunknown keep\n", after, before, after));
  assert(settings.at("community_codes")[0] == "community_codes 7");
  assert(settings.at("cpu_ai")[0] == "cpu_ai 23");
  assert(settings.at("unknown")[0] == "unknown keep");

  RenderOptions active{"fixture.ini", "volume 50\ncpu_ai 20\nkept 1\n"};
  settings_baseline_path = settings_disk_path = active.settings_path;
  settings_baseline = settings_lines(active.snapshot);
  simulated_disk = settings_disk_baseline = active.snapshot;
  assert(reload_window(active, {}) == 0 && writes == 0);
  active.snapshot = "volume 60\ncpu_ai 20\nkept 1\nadded_here 8\n";
  simulated_disk = "volume 70\nkept 2\nadded_here 9\n";
  assert(reload_window(active, {}) == 2);
  auto window = settings_values(active);
  assert(window.at("volume")[0] == "volume 60" && window.at("kept")[0] == "kept 2");
  assert(window.at("added_here")[0] == "added_here 8" && !window.count("cpu_ai"));
  assert(!settings_baseline.count("cpu_ai"));
  assert(!settings_lines(settings_disk_baseline).count("added_here"));
  simulated_disk += (
      "dlss 11\nframegen 1\nhdroutput 1\nreflex 2\n"
      "custompreset 3 2 8 11 144 4\neffects 2\nlightweight 3\nlowpoly 1\n"
      "lowspec 1\nlowspec_look 1\nlowspec_prev_backend d3d11\nlowspec_prev_fps 144\n"
      "lowspec_prev_scale 3\nlowspec_prev_ssaa 2\nlowspec_prev_anisotropy 8\n"
      "lowspec_prev_effects 1\nlowspec_prev_subframe 2\n"
      "retro 1\nlook_fighter 2\nlook_stage 3\nlook_menus 4\nlook_unfiltered 1\n"
      "look_full_models 1\nlook_cap_lifted 1\nlook_saved_fps 120\nlook_saved_subframe 1\n"
      "look_colours 1\nlook_background 2\nlook_background_rgb 112233\n"
      "future_setting keep\n");
  assert(write_settings_file_impl(active, false, {}) && writes == 1);
  const auto saved = settings_lines(simulated_disk);
  assert(saved.at("volume")[0] == "volume 60" && saved.at("added_here")[0] == "added_here 8");
  assert(saved.at("future_setting")[0] == "future_setting keep");
  for (const char* key : {
           "dlss", "framegen", "hdroutput", "reflex", "custompreset", "effects", "lightweight",
           "lowpoly", "lowspec", "lowspec_look", "lowspec_prev_backend", "lowspec_prev_fps",
           "lowspec_prev_scale", "lowspec_prev_ssaa", "lowspec_prev_anisotropy",
           "lowspec_prev_effects", "lowspec_prev_subframe", "retro", "look_fighter", "look_stage",
           "look_menus", "look_unfiltered", "look_full_models", "look_cap_lifted",
           "look_saved_fps", "look_saved_subframe", "look_colours", "look_background",
           "look_background_rgb"})
    assert(!saved.count(key));
  active.settings_path = "other.ini";
  assert(reload_window(active, {}) == 0 && !write_settings_file_impl(active, false, {}) && writes == 1);
}
'''


if __name__ == "__main__":
    main()
