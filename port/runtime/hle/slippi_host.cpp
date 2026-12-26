// Host integration for Slippi menu files, widescreen and session shutdown.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "slippi_host.h"
#include "gecko_data.h"
#include "host.h"
#include "native_practice.h"
#include "slippi_hsd_links.h"
#include "slippi_online.h"
#include "slippi_spectate.h"
#include "sysgen_boot.h"
#include "vcdiff.h"
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <utility>

namespace slippi {
namespace {

std::atomic<float> g_widescreen_request{-1.0f};

// Game files: Sys/GameFiles/GALE01/<name> served as-is, or <name>.diff (VCDIFF) applied to the
// file of the same name from the ISO. Port of SlippiGameFileLoader::LoadFile.
bool read_whole_file(const std::string& path, std::vector<uint8_t>& out, bool* read_failed) {
#ifdef _WIN32
  FILE* f = _wfopen(std::filesystem::u8path(path).c_str(), L"rb");
#else
  FILE* f = std::fopen(path.c_str(), "rb");
#endif
  if (!f) {
    if (errno != ENOENT && errno != ENOTDIR) *read_failed = true;
    return false;
  }
  const long n = std::fseek(f, 0, SEEK_END) == 0 ? std::ftell(f) : -1;
  bool ok = n >= 0 && std::fseek(f, 0, SEEK_SET) == 0;
  if (ok) {
    out.resize((size_t)n);
    ok = n == 0 || std::fread(out.data(), 1, out.size(), f) == out.size();
  }
  std::fclose(f);
  if (!ok) { out.clear(); *read_failed = true; }
  return ok;
}

bool read_mounted_file(const std::string& name, std::vector<uint8_t>* out, bool* read_failed) {
  uint32_t off = 0, size = 0;
  const auto found = host::disc_find_file(name, &off, &size);
  if (found == host::DiscFileResult::ReadFailed) *read_failed = true;
  if (found != host::DiscFileResult::Found || !size) return false;
  out->resize(size);
  if (host::disc_read(off, out->data(), size)) return true;
  out->clear();
  *read_failed = true;
  return false;
}

// The name comes from the game (its code and the disc's codes choose it) and is joined to the
// GameFiles folder: one with "..", a drive colon or a leading separator would reach outside it.
// Such a name is refused (logged once) and reads as a file that is not there.
bool game_file_name_allowed(const std::string& name) {
  const bool bad = name.find("..") != std::string::npos || name.find(':') != std::string::npos ||
                   (!name.empty() && (name[0] == '/' || name[0] == '\\'));
  if (!bad) return true;
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) host::log("slippi: refused a game file name that leaves the GameFiles folder");
  return false;
}

// Read and patch the file outside the linked-file cache lock.
std::vector<uint8_t> build_game_file_contents(const std::string& name, bool* read_failed) {
  std::vector<uint8_t> out;
  if (!game_file_name_allowed(name)) return out;
  std::string base = host::sys_game_file_path(name);
  std::vector<uint8_t> blob;
  if (read_whole_file(base, blob, read_failed)) {
    out = std::move(blob);
    host::log("slippi: served %s (%zu bytes)", name.c_str(), out.size());
    return out;
  }
  if (*read_failed) return out;
  if (host::required_sys_asset(name))
    host::die("Sys generation failed: %s: required Sys asset cannot be read", name.c_str());
  if (read_whole_file(base + ".diff", blob, read_failed)) {
    std::vector<uint8_t> source;
    read_mounted_file(name, &source, read_failed);
    if (*read_failed) return out;
    std::string err;
    if (source.empty() || !host::vcdiff_decode(source.data(), source.size(), blob.data(), blob.size(), out, &err)) {
      host::log("slippi: cannot apply %s.diff (%s)", name.c_str(), source.empty() ? "file not on disc" : err.c_str());
      out.clear();
    } else {
      host::log("slippi: served %s (%zu bytes from ISO + %zu byte diff)", name.c_str(), out.size(), blob.size());
    }
    return out;
  }
  if (!*read_failed) host::log("slippi: game file %s not found in %s", name.c_str(), host::options.sys_dir.c_str());
  return out;
}

// Slippi 3.7.0 ships GameSetup_gui.dat and SlippiCSS_gui.dat with Nintendo's assets replaced by
// links into the player's disc; they are copied in here (Slippi's SlippiGameFileLoader::resolveLinks,
// slippi_hsd_links.h). Keep the resolved file in the session cache. A file whose links
// cannot be resolved is left out.
std::map<std::string, std::vector<uint8_t>> g_linked_files;
std::mutex g_linked_files_mutex;

std::vector<uint8_t> build_game_file(const std::string& name, bool* read_failed) {
  {
    std::lock_guard<std::mutex> lock(g_linked_files_mutex);
    const auto it = g_linked_files.find(name);
    if (it != g_linked_files.end()) return it->second;
  }
  std::vector<uint8_t> out = build_game_file_contents(name, read_failed);
  if (out.empty()) return out;
  std::string error;
  const auto read_disc = [read_failed](const std::string& file, std::vector<uint8_t>* bytes) {
    return read_mounted_file(file, bytes, read_failed);
  };
  const hsd::Status status = hsd::resolve_links(name, out, read_disc, &error,
      [](const std::string& line) { host::log("slippi: %s", line.c_str()); });
  if (*read_failed) {
    host::log("slippi: could not read the disc source for %s; will retry", name.c_str());
    return {};
  }
  if (status == hsd::Status::NoLinks) return out;
  if (status == hsd::Status::Failed) {
    host::log("slippi: could not load %s: %s", name.c_str(), error.c_str());
    out.clear();
  }
  std::lock_guard<std::mutex> lock(g_linked_files_mutex);
  return g_linked_files.emplace(name, std::move(out)).first->second;   // a racing build already stored it: that copy
}

}  // namespace

std::vector<uint8_t> system_game_file(const std::string& name) {
  bool read_failed = false;
  return build_game_file(name, &read_failed);
}

void request_widescreen(float aspect) { g_widescreen_request.store(aspect); }
float widescreen_aspect() { return gecko::option_widescreen_aspect; }

void poll_options() {
  if (host::game_image) {
    const float aspect = g_widescreen_request.exchange(-1.0f);
    if (aspect >= 0.0f && aspect != gecko::option_widescreen_aspect) {
      gecko::option_widescreen_aspect = aspect;
      host::log("widescreen: native camera aspect %.9g", aspect);
    }
  }
  native_practice::tick();
}

void shutdown() {
  spectate::stop();
  native_practice::shutdown();
  online::shutdown();
}

}  // namespace slippi
