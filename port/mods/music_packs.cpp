// SPDX-License-Identifier: GPL-2.0-or-later
#include "music_packs.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <windows.h>
#include <shellapi.h>

namespace host::music_packs {
namespace {
const MuContentServices* files;
DataDirectory data_directory;
using Tracks = std::unordered_map<uint32_t, std::string>;
std::shared_ptr<const Tracks> mounted;

// The game's song files by id (lbaudio_ax.c hps_files), for the stage songs the game reports.
const char* const kSongFiles[] = {
    "1p_qk", "akaneia", "baloon", "bigblue", "castle", "continue", "corneria", "docmari", "ending", "famidemo",
    "ff_1p01", "ff_1p02", "ff_bad", "ff_dk", "ff_emb", "ff_flat", "ff_fox", "ff_fzero", "ff_good", "ff_ice",
    "ff_kirby", "ff_link", "ff_mario", "ff_nes", "ff_poke", "ff_samus", "ff_step1", "ff_step2", "ff_step3", "ff_yoshi",
    "flatzone", "fourside", "gameover", "garden", "greatbay", "greens", "howto", "howto_s", "hyaku", "hyaku2",
    "icemt", "inis1_01", "inis1_02", "inis2_01", "inis2_02", "intro_es", "intro_nm", "item_h", "item_s", "izumi",
    "kongo", "kraid", "menu01", "menu02", "menu3", "mrider", "mutecity", "old_dk", "old_kb", "old_ys",
    "onetto", "onetto2", "opening", "pokesta", "pstadium", "pura", "rcruise", "s_info1", "s_info2", "s_info3",
    "s_new1", "s_new2", "s_newcom", "s_select", "saria", "shrine", "siren", "smari3", "sp_end", "sp_giga",
    "sp_metal", "sp_zako", "swm_15min", "target", "venom", "vl_battle", "vl_castle", "vl_corneria", "vl_cosmos", "vl_figure1",
    "vl_figure2", "vl_fzero", "vl_last_v2", "vs_hyou1", "vs_hyou2", "yorster", "ystory", "zebes", "testnz",
};
// A stage's alternate song -> its main song (lowercase stems), learned as each stage picks its music.
std::mutex g_alternates_mutex;
std::vector<std::pair<std::string, std::string>> g_alternates;
std::string lower(std::string v) {
  std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return v;
}

void log_line(const std::string& message) {
  files->log_line(files->ctx, message.c_str());
}

bool is_track(std::string_view path) {
  return path.rfind("/audio/", 0) == 0 && path.size() >= 4 && path.substr(path.size() - 4) == ".hps";
}

std::filesystem::path music_packs_folder(bool allow_relative) {
  const auto root = data_directory(allow_relative);
  return root ? *root / kDirectory : std::filesystem::path{};
}

void write_track_list(const std::filesystem::path& folder, std::vector<std::string>& paths) {
  std::sort(paths.begin(), paths.end());
  paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
  std::ofstream list(folder / L"Tracks.txt", std::ios::trunc);
  if (!list) return;
  list << "Menu and stage music files on this game disc:\n";
  for (const auto& path : paths) list << path << "\n";
}
}  // namespace

void configure(const MuContentServices* content, DataDirectory root) {
  files = content;
  data_directory = root;
}

void mount() {
  auto tracks = std::make_shared<Tracks>();
  const auto add = [](void* out, const char* path, uint32_t offset) -> int32_t {
    if (is_track(path)) static_cast<Tracks*>(out)->try_emplace(offset, path);
    return 1;
  };
  files->visit_file_paths(files->ctx, MU_FILE_PATH_MOUNTED, add, tracks.get());
  std::atomic_store(&mounted, std::shared_ptr<const Tracks>(tracks));

  const auto folder = music_packs_folder(false);
  if (folder.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  if (ec) return;
  std::vector<std::string> paths;
  paths.reserve(tracks->size());
  for (const auto& [offset, path] : *tracks) paths.push_back(path);
  write_track_list(folder, paths);
}

bool resolve_track(uint32_t offset, std::filesystem::path* out) {
  const auto index = std::atomic_load(&mounted);
  if (index) {
    const auto candidate = index->find(offset);
    if (candidate != index->end() && resolve_path(candidate->second, out)) {
      log_line("jukebox: music pack picked " + out->u8string());
      return true;
    }
  }
  struct RawTrack { uint32_t offset; std::string path; } track{offset, {}};
  const auto find = [](void* result, const char* path, uint32_t at) -> int32_t {
    auto& track = *static_cast<RawTrack*>(result);
    if (at != track.offset) return 1;
    track.path = path;
    return 0;
  };
  if (files->visit_file_paths(files->ctx, MU_FILE_PATH_RAW, find, &track) != MU_CONTENT_OK ||
      !resolve_path(track.path, out)) return false;
  log_line("jukebox: music pack picked " + out->u8string());
  return true;
}

namespace {
bool resolve_in_packs(const std::string& disc_path, std::filesystem::path* out, std::vector<std::string>* visited);
}
bool resolve_path(const std::string& disc_path, std::filesystem::path* out) {
  std::vector<std::string> visited;
  return resolve_in_packs(disc_path, out, &visited);
}
namespace {
// visited: the songs this lookup has already tried. An alternate song with no music of its own plays
// from its stage's main song's, and that one from its own main song's, and so on; a song met twice
// ends the lookup. Two stages that name each other's songs (a mod disc's tables can) made it call
// itself until the jukebox thread ran out of stack.
bool resolve_in_packs(const std::string& disc_path, std::filesystem::path* out, std::vector<std::string>* visited) {
  if (!out || disc_path.empty()) return false;
  const std::string relative_text = !disc_path.empty() && (disc_path[0] == '/' || disc_path[0] == '\\')
      ? disc_path.substr(1) : disc_path;
  const std::filesystem::path disc = std::filesystem::u8path(relative_text).lexically_normal();
  for (const auto& part : disc) if (part == ".." || part == ".") return false;
  const std::string first = disc.begin() == disc.end() ? std::string() : disc.begin()->string();
  if (_stricmp(first.c_str(), "audio") != 0) return false;
  {
    const std::string song = lower(disc.stem().u8string());
    if (std::find(visited->begin(), visited->end(), song) != visited->end()) return false;
    visited->push_back(song);
  }

  const auto root = music_packs_folder(false);
  if (root.empty()) return false;
  const std::filesystem::path direct = root / disc;
  std::error_code ec;
  if (std::filesystem::is_regular_file(direct, ec) && !ec) { *out = direct; return true; }
  ec.clear();
  for (const char* extension : {".mp3", ".wav", ".m4a", ".flac", ".ogg"}) {
    std::filesystem::path alternate = direct;
    alternate.replace_extension(extension);
    if (std::filesystem::is_regular_file(alternate, ec) && !ec) { *out = alternate; return true; }
    ec.clear();
  }
  std::filesystem::path playlist = root / disc.parent_path() / disc.stem();
  // One playlist for several songs (a stage's main and alternate songs): a folder named after each
  // of them joined with "+", such as audio/ystory+smari3/. A folder named after the song alone wins.
  if (!std::filesystem::is_directory(playlist, ec)) {
    ec.clear();
    const std::string stem = disc.stem().u8string();
    std::filesystem::directory_iterator shared(root / disc.parent_path(), std::filesystem::directory_options::skip_permission_denied, ec);
    std::vector<std::filesystem::path> matches;
    for (std::filesystem::directory_iterator end; !ec && shared != end; shared.increment(ec)) {
      std::error_code item_ec;
      if (!shared->is_directory(item_ec) || item_ec) continue;
      const std::string name = shared->path().filename().u8string();
      for (size_t start = 0; start <= name.size();) {
        const size_t plus = std::min(name.find('+', start), name.size());
        if (plus - start == stem.size() && _strnicmp(name.c_str() + start, stem.c_str(), stem.size()) == 0) {
          matches.push_back(shared->path());
          break;
        }
        start = plus + 1;
      }
    }
    ec.clear();
    if (!matches.empty()) { std::sort(matches.begin(), matches.end()); playlist = matches.front(); }   // the same one every time
  }
  ec.clear();
  std::vector<std::filesystem::path> tracks;
  std::filesystem::directory_iterator it(playlist, std::filesystem::directory_options::skip_permission_denied, ec);
  for (std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) {
    std::error_code item_ec;
    if (!it->is_regular_file(item_ec) || item_ec) continue;
    const std::string ext = it->path().extension().string();
    if (_stricmp(ext.c_str(), ".hps") == 0 || _stricmp(ext.c_str(), ".wav") == 0 ||
        _stricmp(ext.c_str(), ".mp3") == 0 || _stricmp(ext.c_str(), ".m4a") == 0 ||
        _stricmp(ext.c_str(), ".flac") == 0 || _stricmp(ext.c_str(), ".ogg") == 0)
      tracks.push_back(it->path());
  }
  if (tracks.empty()) {
    // A stage's alternate song with no music of its own plays from its main song's music, so a
    // folder made for a stage covers the whole stage.
    std::string main;
    { const std::string stem = lower(disc.stem().u8string());
      std::lock_guard<std::mutex> lock(g_alternates_mutex);
      for (const auto& a : g_alternates) if (a.first == stem) { main = a.second; break; } }
    if (main.empty()) return false;
    return resolve_in_packs((disc.parent_path() / std::filesystem::u8path(main + ".hps")).generic_u8string(), out, visited);
  }
  std::sort(tracks.begin(), tracks.end());
  static std::atomic<uint32_t> seed{(uint32_t)GetTickCount() ^ 0x9E3779B9u};
  uint32_t value = seed.fetch_add(0x9E3779B9u, std::memory_order_relaxed);
  value ^= value >> 16;
  value *= 0x7FEB352Du;
  value ^= value >> 15;
  value *= 0x846CA68Bu;
  value ^= value >> 16;
  *out = tracks[value % tracks.size()];
  return true;
}
}  // namespace

void note_stage_songs(int main_song, int alternate_song) {
  constexpr int count = (int)(sizeof kSongFiles / sizeof kSongFiles[0]);
  if (main_song < 0 || main_song >= count || alternate_song < 0 || alternate_song >= count || main_song == alternate_song) return;
  const std::string alt = kSongFiles[alternate_song], main = kSongFiles[main_song];
  std::lock_guard<std::mutex> lock(g_alternates_mutex);
  for (auto& a : g_alternates) if (a.first == alt) { a.second = main; return; }
  g_alternates.emplace_back(alt, main);
  log_line("jukebox: " + alt + " plays from " + main + "'s music pack when it has none of its own");
}
void open_folder() {
  const auto folder = music_packs_folder(true);
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  if (ec) { log_line("jukebox: cannot create music folder (" + ec.message() + ")"); return; }
  if (!std::atomic_load(&mounted)) {
    std::vector<std::string> paths;
    const auto add = [](void* out, const char* path, uint32_t) -> int32_t {
      if (is_track(path)) static_cast<std::vector<std::string>*>(out)->emplace_back(path);
      return 1;
    };
    if (files->visit_file_paths(files->ctx, MU_FILE_PATH_RAW, add, &paths) == MU_CONTENT_OK && !paths.empty())
      write_track_list(folder, paths);
  }
  const auto readme = folder / L"README.txt";
  if (!std::filesystem::exists(readme, ec)) {
    std::ofstream note(readme);
    note << "Custom music / audio packs\n\n"
            "1. In Settings > Audio, enable Use custom music and use Open music packs to open this build's folder.\n"
            "2. Open Tracks.txt for the exact original names. Start the game with its ISO loaded, then open this folder again if the list is missing.\n"
            "3. Extract downloaded ZIP packs first. The audio folder goes directly inside MusicPacks, without an extra pack-name folder.\n"
            "Tracks.txt lists the original menu and stage music files (refresh it from Audio settings while the game is running). For /audio/name.hps, replace it with\n"
            "MusicPacks/audio/name.hps (HPS), or MusicPacks/audio/name.mp3 (MP3), MusicPacks/audio/name.wav\n"
            "(WAV), or another supported audio extension. For a random playlist, put audio files in\n"
            "MusicPacks/audio/name/. The game picks one each time it starts that song.\n"
            "Use the actual name from Tracks.txt in place of name. Keep the file's real extension; renaming an MP3 to HPS does not convert it.\n"
            "One folder can serve several tracks (a stage's main and alternate songs): name it after each joined with +, like MusicPacks/audio/name+othername/.\n"
            "A direct replacement takes priority over the random playlist. Leave and re-enter the stage/menu to start the new song.\n"
            "These packs replace music, not character voices or sound effects. Check the Music and Volume sliders if silent.\n"
            "Windows Media Foundation handles common formats; HPS files must be stereo.\n"
            "Custom tracks play locally; other players do not need the same pack. Vanilla audio mode keeps the disc music.\n";
  }
  ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
}  // namespace host::music_packs
